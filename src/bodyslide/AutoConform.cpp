// SPDX-License-Identifier: GPL-3.0-or-later
/*
BodySlide and Outfit Studio
See the included LICENSE file
*/
// Modified 2026-12-12, 2026-12-13, 2026-12-26 for AutoSlide (headless C++23 auto-conform port, GPL-3.0-or-later).

#include "bodyslide/AutoConform.h"
#include "bodyslide/BuildPipeline.h"
#include "components/DiffData.h"
#include "components/SliderSet.h"
#include "core/Fingerprint.h"
#include "core/PathUtil.h"
#include "utils/PlatformUtil.h"
#include "utils/ProjectUtil.h"

#include <algorithm>
#include <array>
#include <cfloat>
#include <fstream>
#include <limits>
#include <numeric>
#include <random>
#include <sstream>
#include <unordered_map>
#include <unordered_set>

using namespace nifly;

namespace AutoSlide
{
	namespace
	{
		MatTransform ComputeShapeToGlobal(const NifFile& nif, NiShape* shape)
		{
			if (!shape) {
				return MatTransform();
			}
			if (shape->IsSkinned()) {
				MatTransform gts;
				if (nif.GetShapeTransformGlobalToSkin(shape, gts)) {
					return gts.InverseTransform();
				}
				return MatTransform();
			}

			MatTransform ttg = shape->GetTransformToParent();
			NiNode* parent = nif.GetParentNode(shape);
			while (parent) {
				ttg = parent->GetTransformToParent().ComposeTransforms(ttg);
				parent = nif.GetParentNode(parent);
			}
			return ttg;
		}

		bool HasHumanoidBodyBones(const NifFile& nif)
		{
			static constexpr std::array<std::string_view, 22> kBodyBones = {
				"npc spine", "npc spine1", "npc spine2", "npc pelvis",
				"npc l thigh", "npc r thigh", "npc l calf", "npc r calf",
				"npc l upperarm", "npc r upperarm", "npc l forearm", "npc r forearm",
				"npc l hand", "npc r hand", "npc l foot", "npc r foot",
				"npc l breast", "npc r breast", "npc l butt", "npc r butt",
				"npc l clavicle", "npc r clavicle"
			};

			auto matchesBonePrefix = [](std::string_view lowerBone) -> bool {
				for (std::string_view prefix : kBodyBones) {
					if (lowerBone == prefix) {
						return true;
					}
					if (lowerBone.size() > prefix.size() &&
						lowerBone.starts_with(prefix) &&
						(lowerBone[prefix.size()] == ' ' || lowerBone[prefix.size()] == '[')) {
						return true;
					}
				}
				return false;
			};

			std::vector<std::string> boneNames;
			for (auto* shape : nif.GetShapes()) {
				if (!shape || !shape->IsSkinned()) {
					continue;
				}
				boneNames.clear();
				nif.GetShapeBoneList(shape, boneNames);
				for (const auto& bn : boneNames) {
					if (matchesBonePrefix(PathUtil::ToLowerAscii(bn))) {
						return true;
					}
				}
			}
			return false;
		}

		bool LoadNifFromPathOrMemory(
			const std::filesystem::path& diskPath,
			const std::string& memBytes,
			NifFile& outNif,
			std::string& outError)
		{
			if (!memBytes.empty()) {
				std::istringstream iss(memBytes, std::ios::in | std::ios::binary);
				if (outNif.Load(iss) != 0 || !outNif.IsValid()) {
					outError = "Unable to load in-memory NIF";
					return false;
				}
				return true;
			}

			std::fstream inFile;
			PlatformUtil::OpenFileStream(inFile, PathUtil::PathToUtf8(diskPath), std::ios::in | std::ios::binary);
			if (!inFile.is_open() || outNif.Load(inFile) != 0 || !outNif.IsValid()) {
				outError = "Unable to load NIF: " + PathUtil::PathToUtf8(diskPath);
				return false;
			}
			return true;
		}

		void SetBodyTriExtraData(NifFile& nif, const std::string& triPath)
		{
			auto& hdr = nif.GetHeader();
			std::vector<uint32_t> obsoleteIds;
			for (uint32_t id = 0; id < hdr.GetNumBlocks(); ++id) {
				auto* strData = hdr.GetBlock<NiStringExtraData>(id);
				if (strData && strData->name.get() == "BODYTRI") {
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

		struct ExistingTriCheck
		{
			bool hasBodyTri = false;
			std::string triRelPath;
			bool hasAutoSlideMarker = false;
		};

		ExistingTriCheck InspectExistingExtraData(NifFile& nif)
		{
			ExistingTriCheck res;
			auto& hdr = nif.GetHeader();
			for (uint32_t id = 0; id < hdr.GetNumBlocks(); ++id) {
				auto* strData = hdr.GetBlock<NiStringExtraData>(id);
				if (!strData) {
					continue;
				}
				const std::string& name = strData->name.get();
				if (name == "BODYTRI" && !strData->stringData.get().empty()) {
					res.hasBodyTri = true;
					res.triRelPath = strData->stringData.get();
				} else if (name == "AutoSlide") {
					res.hasAutoSlideMarker = true;
				}
			}
			return res;
		}

		struct ProxEntry
		{
			std::uint16_t refIdx = 0;
			float invDist = 0.0f;
			float refX = 0.0f;
		};
	}

	bool ConformReference::Load(
		const CatalogSetEntry& bodyEntry,
		const std::filesystem::path& projectPath,
		ConformReference& outRef,
		std::string& outError)
	{
		outRef = ConformReference{};
		outRef.setName = bodyEntry.name;
		outRef.outputStem = bodyEntry.outputStem;
		outRef.fingerprint = Fingerprint::ComputeReferenceBodyFingerprint(bodyEntry, projectPath);

		ProjectUtil::SetProjectPath(PathUtil::PathToUtf8(projectPath));

		SliderSetFile sliderDoc;
		sliderDoc.Open(bodyEntry.sourceFile);
		if (sliderDoc.fail()) {
			outError = "Unable to open reference SliderSet file: " + bodyEntry.sourceFile;
			return false;
		}

		SliderSet sliderSet;
		if (sliderDoc.GetSet(bodyEntry.name, sliderSet, true, "", true) != 0) {
			outError = "Unable to load reference SliderSet '" + bodyEntry.name + "'";
			return false;
		}

		sliderSet.SetBaseDataPath(PathUtil::PathToUtf8(projectPath / "ShapeData"));

		NifFile nif;
		{
			std::fstream inFile;
			PlatformUtil::OpenFileStream(inFile, sliderSet.GetInputFileName(), std::ios::in | std::ios::binary);
			if (!inFile.is_open() || nif.Load(inFile) != 0 || !nif.IsValid()) {
				outError = "Unable to load reference body NIF: " + sliderSet.GetInputFileName();
				return false;
			}
		}

		if (!nif.GetHeader().GetVersion().IsSSE()) {
			outError = "Reference body NIF is not Skyrim SE (stream 100): " + sliderSet.GetInputFileName();
			return false;
		}

		DiffDataSets refDiffs;
		sliderSet.LoadSetDiffData(refDiffs);

		// Pick the primary reference shape: largest vertex count (<= 65535) with at least one eligible slider diff.
		NiShape* bestShape = nullptr;
		std::string bestTarget;
		std::uint32_t bestVerts = 0;

		for (auto it = sliderSet.ShapesBegin(); it != sliderSet.ShapesEnd(); ++it) {
			NiShape* shape = nif.FindBlockByName<NiShape>(it->first);
			if (!shape) {
				continue;
			}
			const std::uint32_t nv = shape->GetNumVertices();
			if (nv == 0 || nv > (std::numeric_limits<std::uint16_t>::max)()) {
				continue;
			}

			bool hasAnyDiff = false;
			for (size_t s = 0; s < sliderSet.size(); ++s) {
				if (sliderSet[s].bZap || sliderSet[s].bUV || sliderSet[s].bClamp) {
					continue;
				}
				const std::string dn = sliderSet[s].TargetDataName(it->second.targetShape);
				if (dn.empty()) {
					continue;
				}
				auto* diffSet = refDiffs.GetDiffSet(dn);
				if (diffSet && !diffSet->empty()) {
					hasAnyDiff = true;
					break;
				}
			}

			if (hasAnyDiff && nv > bestVerts) {
				bestVerts = nv;
				bestShape = shape;
				bestTarget = it->second.targetShape;
			}
		}

		if (!bestShape || bestVerts == 0) {
			outError = "No eligible reference shape with slider diffs found in '" + bodyEntry.name + "'";
			return false;
		}

		outRef.refShapeName = bestShape->name.get();
		outRef.refShapeToGlobal = ComputeShapeToGlobal(nif, bestShape);

		std::vector<Vector3> rawVerts;
		if (!nif.GetVertsForShape(bestShape, rawVerts) || rawVerts.empty()) {
			outError = "Unable to read vertices from reference shape '" + outRef.refShapeName + "'";
			return false;
		}

		outRef.refGlobalVerts.resize(rawVerts.size());
		for (std::size_t i = 0; i < rawVerts.size(); ++i) {
			outRef.refGlobalVerts[i] = outRef.refShapeToGlobal.ApplyTransform(rawVerts[i]);
		}

		// Build kd_tree in deterministic shuffled order for balanced O(log N) depth.
		std::vector<std::uint16_t> order(outRef.refGlobalVerts.size());
		std::iota(order.begin(), order.end(), std::uint16_t{ 0 });
		std::mt19937 rng(0x5EED1234U);
		std::shuffle(order.begin(), order.end(), rng);

		outRef.refTree = std::make_unique<kd_tree<std::uint16_t>>(nullptr, 0);
		if (!order.empty()) {
			outRef.refTree->root = std::make_unique<kd_tree<std::uint16_t>::kd_node>(
				&outRef.refGlobalVerts[order[0]], order[0]);
			for (std::size_t i = 1; i < order.size(); ++i) {
				outRef.refTree->root->add(&outRef.refGlobalVerts[order[i]], order[i], 0);
			}
		}

		// Flatten all non-zap, non-UV, non-clamp sliders for fast lock-free worker access.
		const std::size_t nVerts = outRef.refGlobalVerts.size();
		for (size_t s = 0; s < sliderSet.size(); ++s) {
			if (sliderSet[s].bZap || sliderSet[s].bUV || sliderSet[s].bClamp) {
				continue;
			}
			const std::string dn = sliderSet[s].TargetDataName(bestTarget);
			if (dn.empty()) {
				continue;
			}
			auto* diffSet = refDiffs.GetDiffSet(dn);
			if (!diffSet || diffSet->empty()) {
				continue;
			}

			ConformSlider cs;
			cs.name = sliderSet[s].name;
			cs.deltas.assign(nVerts, Vector3{});
			cs.hasDelta.assign(nVerts, 0);

			bool anyNonZero = false;
			for (const auto& [vIdx, delta] : *diffSet) {
				if (vIdx < nVerts && !delta.IsZero(true)) {
					cs.deltas[vIdx] = delta;
					cs.hasDelta[vIdx] = 1;
					anyNonZero = true;
				}
			}

			if (anyNonZero) {
				outRef.sliders.push_back(std::move(cs));
			}
		}

		if (outRef.sliders.empty()) {
			outError = "Reference body '" + bodyEntry.name + "' produced 0 non-empty sliders";
			return false;
		}

		return true;
	}

	void ConformReference::QueryNearest(
		const Vector3& pt,
		float radius,
		std::vector<kd_query_result<std::uint16_t>>& outResults) const
	{
		outResults.clear();
		if (!refTree || !refTree->root) {
			return;
		}

		float mindist = radius > 0.0f ? radius : (std::numeric_limits<float>::max)();
		refTree->root->find_closest(&pt, outResults, radius, mindist, 0);
		std::sort(outResults.begin(), outResults.end());
	}

	ConformInMemoryResult AutoConform::ConformInMemory(const ConformRequest& req)
	{
		ConformInMemoryResult result;
		result.layout = req.layout;

		if (!req.reference || req.reference->sliders.empty() || req.reference->refGlobalVerts.empty()) {
			result.status = ConformInMemoryResult::Status::NotEligible;
			result.errorMessage = "Missing or empty ConformReference";
			return result;
		}

		const std::filesystem::path basePath = req.dataDir / PathUtil::Utf8Path(req.outputStem);
		const std::filesystem::path pathZero(basePath.native() + L"_0.nif");
		const std::filesystem::path pathOne(basePath.native() + L"_1.nif");
		const std::filesystem::path pathSingle(basePath.native() + L".nif");

		std::string loadErr;
		switch (req.layout) {
		case OutputNifLayout::GenWeights:
			if (!LoadNifFromPathOrMemory(pathOne, req.memNifBig, result.nifBig, loadErr) ||
				!LoadNifFromPathOrMemory(pathZero, req.memNifSmall, result.nifSmall, loadErr)) {
				result.status = ConformInMemoryResult::Status::FailedLoadNif;
				result.errorMessage = loadErr;
				return result;
			}
			break;
		case OutputNifLayout::SingleZeroOnly:
			if (!LoadNifFromPathOrMemory(pathZero, !req.memNifSmall.empty() ? req.memNifSmall : req.memNifBig, result.nifBig, loadErr)) {
				result.status = ConformInMemoryResult::Status::FailedLoadNif;
				result.errorMessage = loadErr;
				return result;
			}
			break;
		case OutputNifLayout::SingleOneOnly:
			if (!LoadNifFromPathOrMemory(pathOne, req.memNifBig, result.nifBig, loadErr)) {
				result.status = ConformInMemoryResult::Status::FailedLoadNif;
				result.errorMessage = loadErr;
				return result;
			}
			break;
		case OutputNifLayout::SingleNoSuffix:
		default:
			if (!LoadNifFromPathOrMemory(pathSingle, req.memNifBig, result.nifBig, loadErr)) {
				result.status = ConformInMemoryResult::Status::FailedLoadNif;
				result.errorMessage = loadErr;
				return result;
			}
			break;
		}

		const auto& ver = result.nifBig.GetHeader().GetVersion();
		if (!ver.IsSSE()) {
			result.status = ConformInMemoryResult::Status::UnsupportedNifVersion;
			result.errorMessage = "Unsupported NIF stream version " + std::to_string(ver.Stream()) +
			                      " (expected Skyrim SE stream 100)";
			return result;
		}
		if (req.layout == OutputNifLayout::GenWeights && !result.nifSmall.GetHeader().GetVersion().IsSSE()) {
			result.status = ConformInMemoryResult::Status::UnsupportedNifVersion;
			result.errorMessage = "Unsupported _0 NIF stream version";
			return result;
		}

		if (req.skipIfAlreadyMorphed) {
			const auto existing = InspectExistingExtraData(result.nifBig);
			if (existing.hasBodyTri && !existing.hasAutoSlideMarker) {
				if (!req.memNifBig.empty()) {
					result.status = ConformInMemoryResult::Status::AlreadyMorphed;
					return result;
				}
				const std::string relTri = PathUtil::NormalizeMeshRelPath(existing.triRelPath);
				std::error_code ec;
				if (!relTri.empty() && std::filesystem::is_regular_file(req.dataDir / PathUtil::Utf8Path(relTri), ec)) {
					result.status = ConformInMemoryResult::Status::AlreadyMorphed;
					return result;
				}
			}
		}

		if (!HasHumanoidBodyBones(result.nifBig)) {
			result.status = ConformInMemoryResult::Status::NotEligible;
			result.errorMessage = "No humanoid body/limb bones found";
			return result;
		}

		const auto bigShapes = result.nifBig.GetShapes();
		if (req.layout == OutputNifLayout::GenWeights) {
			const auto smallShapes = result.nifSmall.GetShapes();
			if (bigShapes.size() != smallShapes.size()) {
				result.status = ConformInMemoryResult::Status::VertexCountMismatch;
				result.errorMessage = "Shape count mismatch between _1 and _0 NIFs";
				return result;
			}
		}

		// Detect ambiguous duplicate shape names (do NOT rename shapes so HDT-SMP XMLs remain valid).
		struct NameInfo
		{
			std::size_t count = 0;
			std::uint32_t firstVerts = 0;
			bool differingVerts = false;
		};
		std::unordered_map<std::string, NameInfo> nameCounts;
		for (auto* shape : bigShapes) {
			if (!shape) {
				continue;
			}
			const std::string lower = PathUtil::ToLowerAscii(shape->name.get());
			auto& ni = nameCounts[lower];
			const std::uint32_t nv = shape->GetNumVertices();
			if (ni.count == 0) {
				ni.firstVerts = nv;
			} else if (ni.firstVerts != nv) {
				ni.differingVerts = true;
			}
			++ni.count;
		}

		const bool applyPreset = !req.presetName.empty() && req.presets != nullptr;
		const ConformReference& ref = *req.reference;
		const int maxResults = (std::max)(1, req.options.maxResults);
		const float radius = req.options.proximityRadius > 0.0f ? req.options.proximityRadius : 10.0f;
		const int smoothIterations = (std::max)(0, req.options.smoothIterations);
		const float smoothStrength = std::clamp(req.options.smoothStrength, 0.0f, 1.0f);

		std::vector<NiShape*> conformable;
		std::unordered_set<std::string> emittedShapes;
		for (auto* shape : bigShapes) {
			if (!shape || !shape->IsSkinned()) {
				continue;
			}

			const std::string shapeName = shape->name.get();
			const std::string lowerShape = PathUtil::ToLowerAscii(shapeName);
			if (const auto nit = nameCounts.find(lowerShape); nit != nameCounts.end() && nit->second.count > 1 && nit->second.differingVerts) {
				result.warnings.push_back("Skipped ambiguous duplicate shape name '" + shapeName + "'");
				continue;
			}
			if (!emittedShapes.insert(lowerShape).second) {
				continue;
			}

			const std::uint32_t numVerts = shape->GetNumVertices();
			if (numVerts == 0 || numVerts > (std::numeric_limits<std::uint16_t>::max)()) {
				continue;
			}

			// Checked for all shapes before the first one is conformed, which can take many seconds.
			if (req.layout == OutputNifLayout::GenWeights) {
				const auto* shapeSmall = result.nifSmall.FindBlockByName<NiShape>(shapeName);
				if (!shapeSmall || shapeSmall->GetNumVertices() != numVerts) {
					result.status = ConformInMemoryResult::Status::VertexCountMismatch;
					result.errorMessage = "Vertex count mismatch on shape '" + shapeName + "'";
					return result;
				}
			}
			conformable.push_back(shape);
		}

		std::vector<kd_query_result<std::uint16_t>> queryBuf;
		for (auto* shape : conformable) {
			const std::string shapeName = shape->name.get();
			const std::uint32_t numVerts = shape->GetNumVertices();

			NiShape* shapeSmall = nullptr;
			std::vector<Vector3> vertsLow;
			if (req.layout == OutputNifLayout::GenWeights) {
				shapeSmall = result.nifSmall.FindBlockByName<NiShape>(shapeName);
				if (applyPreset) {
					result.nifSmall.GetVertsForShape(shapeSmall, vertsLow);
				}
			}

			std::vector<Vector3> rawVerts;
			if (!result.nifBig.GetVertsForShape(shape, rawVerts) || rawVerts.size() != numVerts) {
				continue;
			}

			const MatTransform shapeToGlobal = ComputeShapeToGlobal(result.nifBig, shape);
			const MatTransform globalToShape = shapeToGlobal.InverseTransform();
			const MatTransform deltaTransform = globalToShape.ComposeTransforms(ref.refShapeToGlobal);
			const bool needTransform = !deltaTransform.IsNearlyEqualTo(MatTransform());

			// Build compact per-vertex proximity cache against reference body.
			std::vector<std::vector<ProxEntry>> prox(numVerts);
			for (std::uint32_t i = 0; i < numVerts; ++i) {
				const Vector3 gv = shapeToGlobal.ApplyTransform(rawVerts[i]);
				ref.QueryNearest(gv, radius, queryBuf);
				const std::size_t n = (std::min)(queryBuf.size(), static_cast<std::size_t>(maxResults));
				prox[i].reserve(n);
				for (std::size_t j = 0; j < n; ++j) {
					const float dist = queryBuf[j].distance;
					const float invDist = (dist == 0.0f) ? 1000.0f : (1.0f / dist);
					const std::uint16_t refIdx = queryBuf[j].vertex_index;
					prox[i].push_back(ProxEntry{ refIdx, invDist, ref.refGlobalVerts[refIdx].x });
				}
			}

			// Precompute adjacency and UV-seam weld groups for Laplacian smoothing.
			std::vector<std::vector<std::uint16_t>> adjVerts;
			std::vector<int> weldGroupId;
			std::vector<std::vector<std::uint16_t>> weldGroups;
			if (smoothIterations > 0 && smoothStrength > 0.0f) {
				adjVerts.resize(numVerts);
				std::vector<Triangle> tris;
				shape->GetTriangles(tris);
				for (const auto& t : tris) {
					if (t.p1 >= numVerts || t.p2 >= numVerts || t.p3 >= numVerts) {
						continue;
					}
					auto addEdge = [&](std::uint16_t a, std::uint16_t b) {
						if (a != b) {
							auto& list = adjVerts[a];
							if (std::find(list.begin(), list.end(), b) == list.end()) {
								list.push_back(b);
							}
						}
					};
					addEdge(t.p1, t.p2);
					addEdge(t.p2, t.p1);
					addEdge(t.p2, t.p3);
					addEdge(t.p3, t.p2);
					addEdge(t.p3, t.p1);
					addEdge(t.p1, t.p3);
				}

				weldGroupId.assign(numVerts, -1);
				SortingMatcher matcher(rawVerts.data(), static_cast<std::uint16_t>(numVerts));
				for (const auto& match : matcher.matches) {
					if (match.size() <= 1) {
						continue;
					}
					const int gid = static_cast<int>(weldGroups.size());
					weldGroups.push_back(match);
					for (std::uint16_t vIdx : match) {
						if (vIdx < numVerts) {
							weldGroupId[vIdx] = gid;
						}
					}
				}
			}

			std::vector<Vector3> vertsHigh;
			if (applyPreset) {
				vertsHigh = rawVerts;
			}
			bool modifiedVerts = false;
			bool shapeConformed = false;

			std::vector<Vector3> current(numVerts);
			std::vector<Vector3> next(numVerts);
			std::vector<std::uint8_t> hasValue(numVerts, 0);
			std::vector<std::uint8_t> isCandidate(numVerts, 0);
			std::vector<std::uint16_t> candidates;
			std::vector<Vector3> effectBuf;
			std::vector<float> invDistBuf;

			auto addCandidate = [&](std::uint16_t idx) {
				if (idx < numVerts && !isCandidate[idx]) {
					isCandidate[idx] = 1;
					candidates.push_back(idx);
				}
			};
			auto addCandidateWithWelds = [&](std::uint16_t idx) {
				if (idx >= numVerts) {
					return;
				}
				const int gid = weldGroupId[idx];
				if (gid >= 0) {
					for (std::uint16_t w : weldGroups[static_cast<std::size_t>(gid)]) {
						addCandidate(w);
					}
				} else {
					addCandidate(idx);
				}
			};
			auto syncWelds = [&](std::vector<Vector3>& values, std::vector<std::uint8_t>* valueFlags) {
				for (const auto& wg : weldGroups) {
					bool anyInCandidates = false;
					for (std::uint16_t w : wg) {
						if (isCandidate[w]) {
							anyInCandidates = true;
							break;
						}
					}
					if (!anyInCandidates) {
						continue;
					}
					Vector3 total;
					int count = 0;
					for (std::uint16_t w : wg) {
						if (valueFlags && !(*valueFlags)[w]) {
							continue;
						}
						total += values[w];
						++count;
					}
					if (count == 0) {
						continue;
					}
					const Vector3 avg = total / static_cast<float>(count);
					for (std::uint16_t w : wg) {
						values[w] = avg;
						if (valueFlags) {
							(*valueFlags)[w] = 1;
						}
					}
				}
			};

			for (const auto& slider : ref.sliders) {
				std::fill(hasValue.begin(), hasValue.end(), 0);
				std::fill(isCandidate.begin(), isCandidate.end(), 0);
				candidates.clear();
				bool anyVertMoved = false;

				for (std::uint32_t i = 0; i < numVerts; ++i) {
					const auto& vertProx = prox[i];
					if (vertProx.empty()) {
						continue;
					}

					// Closest proximity vertex has zero movement -> zero result (matches Automorph.cpp:605).
					if (!slider.hasDelta[vertProx[0].refIdx]) {
						continue;
					}

					effectBuf.clear();
					invDistBuf.clear();
					float invDistTotal = 0.0f;

					for (const auto& pe : vertProx) {
						if (!slider.hasDelta[pe.refIdx]) {
							continue;
						}
						Vector3 eff = slider.deltas[pe.refIdx];
						if (req.options.noSqueeze) {
							const bool sameSign = (eff.x > 0.0f && pe.refX > 0.0f) || (eff.x < 0.0f && pe.refX < 0.0f);
							if (!sameSign) {
								eff.x = 0.0f;
							}
						}
						invDistTotal += pe.invDist;
						invDistBuf.push_back(pe.invDist);
						effectBuf.push_back(eff);
					}

					if (effectBuf.empty() || invDistTotal <= 0.0f) {
						continue;
					}

					Vector3 totalMove;
					for (std::size_t j = 0; j < effectBuf.size(); ++j) {
						totalMove += effectBuf[j] * (invDistBuf[j] / invDistTotal);
					}

					if (needTransform) {
						totalMove = deltaTransform.ApplyTransformToDiff(totalMove);
					}

					if (totalMove.IsZero(true)) {
						continue;
					}

					current[i] = totalMove;
					hasValue[i] = 1;
					anyVertMoved = true;
				}

				if (!anyVertMoved) {
					continue;
				}

				if (smoothIterations > 0 && smoothStrength > 0.0f) {
					for (std::uint32_t i = 0; i < numVerts; ++i) {
						if (!hasValue[i]) {
							current[i].Zero();
							continue;
						}
						addCandidateWithWelds(static_cast<std::uint16_t>(i));
						for (std::uint16_t adj : adjVerts[i]) {
							addCandidateWithWelds(adj);
						}
					}

					syncWelds(current, &hasValue);

					for (int iter = 0; iter < smoothIterations; ++iter) {
						next = current;
						for (std::uint16_t idx : candidates) {
							const auto& adj = adjVerts[idx];
							if (adj.empty()) {
								continue;
							}
							Vector3 total;
							for (std::uint16_t adjIdx : adj) {
								total += current[adjIdx];
							}
							const Vector3 avg = total / static_cast<float>(adj.size());
							next[idx] = (current[idx] * (1.0f - smoothStrength)) + (avg * smoothStrength);
						}
						syncWelds(next, nullptr);
						current.swap(next);
					}

					auto morph = std::make_shared<MorphData>();
					morph->name = slider.name;
					morph->type = MORPHTYPE_POSITION;
					for (std::uint16_t idx : candidates) {
						if (!current[idx].IsZero(true)) {
							morph->offsets.emplace(idx, current[idx]);
						}
					}

					if (!morph->offsets.empty()) {
						result.tri.AddMorph(shapeName, morph);
						++result.conformedSliders;
						shapeConformed = true;

						if (applyPreset) {
							float valBig = 0.0f;
							float valSmall = 0.0f;
							const_cast<PresetCollection*>(req.presets)->GetBigPreset(req.presetName, slider.name, valBig);
							if (req.layout == OutputNifLayout::GenWeights) {
								const_cast<PresetCollection*>(req.presets)->GetSmallPreset(req.presetName, slider.name, valSmall);
							}
							if (valBig != 0.0f) {
								for (const auto& [vIdx, off] : morph->offsets) {
									vertsHigh[vIdx] += off * valBig;
								}
								modifiedVerts = true;
							}
							if (req.layout == OutputNifLayout::GenWeights && valSmall != 0.0f) {
								for (const auto& [vIdx, off] : morph->offsets) {
									vertsLow[vIdx] += off * valSmall;
								}
								modifiedVerts = true;
							}
						}
					}
				} else {
					auto morph = std::make_shared<MorphData>();
					morph->name = slider.name;
					morph->type = MORPHTYPE_POSITION;
					for (std::uint32_t i = 0; i < numVerts; ++i) {
						if (hasValue[i] && !current[i].IsZero(true)) {
							morph->offsets.emplace(static_cast<std::uint16_t>(i), current[i]);
						}
					}

					if (!morph->offsets.empty()) {
						result.tri.AddMorph(shapeName, morph);
						++result.conformedSliders;
						shapeConformed = true;

						if (applyPreset) {
							float valBig = 0.0f;
							float valSmall = 0.0f;
							const_cast<PresetCollection*>(req.presets)->GetBigPreset(req.presetName, slider.name, valBig);
							if (req.layout == OutputNifLayout::GenWeights) {
								const_cast<PresetCollection*>(req.presets)->GetSmallPreset(req.presetName, slider.name, valSmall);
							}
							if (valBig != 0.0f) {
								for (const auto& [vIdx, off] : morph->offsets) {
									vertsHigh[vIdx] += off * valBig;
								}
								modifiedVerts = true;
							}
							if (req.layout == OutputNifLayout::GenWeights && valSmall != 0.0f) {
								for (const auto& [vIdx, off] : morph->offsets) {
									vertsLow[vIdx] += off * valSmall;
								}
								modifiedVerts = true;
							}
						}
					}
				}
			}

			if (shapeConformed) {
				++result.conformedShapes;
			}

			if (modifiedVerts) {
				result.presetBaked = true;
				result.nifBig.SetVertsForShape(shape, vertsHigh);
				result.nifBig.CalcNormalsForShape(shape, false, true);
				result.nifBig.CalcTangentsForShape(shape);
				if (shapeSmall) {
					result.nifSmall.SetVertsForShape(shapeSmall, vertsLow);
					result.nifSmall.CalcNormalsForShape(shapeSmall, false, true);
					result.nifSmall.CalcTangentsForShape(shapeSmall);
				}
			}
		}

		if (result.tri.GetShapeCount(MORPHTYPE_POSITION) == 0) {
			result.status = ConformInMemoryResult::Status::NoMorphsGenerated;
			result.errorMessage = "No non-zero morphs generated for '" + req.outputStem + "'";
			return result;
		}

		result.hasTri = true;
		const std::string triPathTrimmed = BuildPipeline::GetBodyTriPathTrimmed(req.outputStem);

		auto finalizeNif = [&](NifFile& nif) {
			SetBodyTriExtraData(nif, triPathTrimmed);
			for (auto* s : nif.GetShapes()) {
				if (s) {
					nif.SetShapeDynamic(s->name.get());
				}
			}
			if (req.stampAutoSlideMarker && !req.fingerprint.empty()) {
				BuildPipeline::StampAutoSlideMarker(nif, req.fingerprint, result.presetBaked);
			}
		};

		finalizeNif(result.nifBig);
		if (req.layout == OutputNifLayout::GenWeights) {
			finalizeNif(result.nifSmall);
		}

		return result;
	}
}
