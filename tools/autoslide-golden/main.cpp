// SPDX-License-Identifier: GPL-3.0-or-later
#include "bodyslide/AutoConform.h"
#include "bodyslide/BuildPipeline.h"
#include "core/Catalog.h"
#include "core/Fingerprint.h"
#include "core/PathUtil.h"
#include "core/ProjectLocator.h"
#include "core/Writer.h"
#include "files/TriFile.h"

#include <NifFile.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <string>
#include <vector>

namespace
{
	using namespace AutoSlide;

	void PrintUsage()
	{
		std::cout <<
			"autoslide-golden - Headless BodySlide golden build & structural NIF/TRIP diff CLI\n\n"
			"Build mode:\n"
			"  autoslide-golden --project-path <dir> --out-dir <dir> (--set <name>... | --all)\n"
			"                   [--preset <name>] [--body-set <name>] [--no-tri] [--marker]\n\n"
			"Conform mode:\n"
			"  autoslide-golden --conform --project-path <dir> --ref-set <name> --input-nif <file> --out-dir <dir>\n"
			"                   [--ref-osp <file>] [--preset <name>] [--marker]\n\n"
			"Compare mode:\n"
			"  autoslide-golden --compare <dirA> <dirB>\n\n"
			"Options:\n"
			"  --project-path <dir>  BodySlide project root (contains SliderSets/, ShapeData/, etc.)\n"
			"  --out-dir <dir>       Output Data directory\n"
			"  --set <name>          Build specific SliderSet (repeatable)\n"
			"  --all                 Build all resolved winning SliderSets\n"
			"  --preset <name>       Preset name (default: empty = zeroed sliders)\n"
			"  --body-set <name>     Start armor from the slider values of this male body set, like the plugin does\n"
			"  --no-tri              Disable .tri morph generation\n"
			"  --marker              Stamp AutoSlide root marker (OFF by default for golden diff)\n"
			"  --compare <A> <B>     Structurally compare all .nif and .tri files between A and B\n"
			"  --help, -h            Show this help\n";
	}

	std::map<std::string, std::filesystem::path> CollectFilesByRelPath(const std::filesystem::path& root)
	{
		std::map<std::string, std::filesystem::path> out;
		std::error_code ec;
		if (!std::filesystem::is_directory(root, ec)) {
			return out;
		}
		for (const auto& entry : std::filesystem::recursive_directory_iterator(root, ec)) {
			if (ec || !entry.is_regular_file(ec)) {
				continue;
			}
			const auto rel = std::filesystem::relative(entry.path(), root, ec);
			if (ec) {
				continue;
			}
			const auto ext = PathUtil::ToLowerAscii(PathUtil::PathToUtf8(entry.path().extension()));
			if (ext == ".nif" || ext == ".tri") {
				out[PathUtil::NormalizeDataRelPath(PathUtil::PathToUtf8(rel))] = entry.path();
			}
		}
		return out;
	}

	bool CompareNifFiles(const std::string& rel, const std::filesystem::path& aPath, const std::filesystem::path& bPath)
	{
		std::ifstream inA(aPath, std::ios::binary);
		std::ifstream inB(bPath, std::ios::binary);
		nifly::NifFile nifA, nifB;
		if (nifA.Load(inA) != 0 || !nifA.IsValid()) {
			std::cerr << "[FAIL] " << rel << ": unable to load A\n";
			return false;
		}
		if (nifB.Load(inB) != 0 || !nifB.IsValid()) {
			std::cerr << "[FAIL] " << rel << ": unable to load B\n";
			return false;
		}

		const auto shapesA = nifA.GetShapes();
		const auto shapesB = nifB.GetShapes();
		if (shapesA.size() != shapesB.size()) {
			std::cerr << "[FAIL] " << rel << ": shape count mismatch (" << shapesA.size() << " vs " << shapesB.size() << ")\n";
			return false;
		}

		constexpr float kEps = 1e-4f;
		for (std::size_t i = 0; i < shapesA.size(); ++i) {
			auto* sA = shapesA[i];
			auto* sB = nifB.FindBlockByName<nifly::NiShape>(sA->name.get());
			if (!sB) {
				std::cerr << "[FAIL] " << rel << ": missing shape '" << sA->name.get() << "' in B\n";
				return false;
			}

			if (sA->GetNumVertices() != sB->GetNumVertices()) {
				std::cerr << "[FAIL] " << rel << " shape '" << sA->name.get() << "': vertex count mismatch ("
				          << sA->GetNumVertices() << " vs " << sB->GetNumVertices() << ")\n";
				return false;
			}

			std::vector<nifly::Vector3> vA, vB;
			nifA.GetVertsForShape(sA, vA);
			nifB.GetVertsForShape(sB, vB);
			float maxPosDelta = 0.0f;
			for (std::size_t k = 0; k < std::min(vA.size(), vB.size()); ++k) {
				maxPosDelta = (std::max)(maxPosDelta, std::abs(vA[k].x - vB[k].x));
				maxPosDelta = (std::max)(maxPosDelta, std::abs(vA[k].y - vB[k].y));
				maxPosDelta = (std::max)(maxPosDelta, std::abs(vA[k].z - vB[k].z));
			}
			if (maxPosDelta > kEps) {
				std::cerr << "[FAIL] " << rel << " shape '" << sA->name.get() << "': max pos delta " << maxPosDelta << "\n";
				return false;
			}

			std::vector<nifly::Vector2> uvA, uvB;
			nifA.GetUvsForShape(sA, uvA);
			nifB.GetUvsForShape(sB, uvB);
			if (uvA.size() != uvB.size()) {
				std::cerr << "[FAIL] " << rel << " shape '" << sA->name.get() << "': UV count mismatch\n";
				return false;
			}
			float maxUvDelta = 0.0f;
			for (std::size_t k = 0; k < uvA.size(); ++k) {
				maxUvDelta = (std::max)(maxUvDelta, std::abs(uvA[k].u - uvB[k].u));
				maxUvDelta = (std::max)(maxUvDelta, std::abs(uvA[k].v - uvB[k].v));
			}
			if (maxUvDelta > kEps) {
				std::cerr << "[FAIL] " << rel << " shape '" << sA->name.get() << "': max UV delta " << maxUvDelta << "\n";
				return false;
			}
		}

		auto getBodyTri = [](nifly::NifFile& nif) -> std::string {
			auto& hdr = nif.GetHeader();
			for (std::uint32_t id = 0; id < hdr.GetNumBlocks(); ++id) {
				auto* s = hdr.GetBlock<nifly::NiStringExtraData>(id);
				if (s && s->name.get() == "BODYTRI") {
					return s->stringData.get();
				}
			}
			return {};
		};
		const std::string triA = getBodyTri(nifA);
		const std::string triB = getBodyTri(nifB);
		if (!PathUtil::EqualsInsens(triA, triB)) {
			std::cerr << "[FAIL] " << rel << ": BODYTRI mismatch ('" << triA << "' vs '" << triB << "')\n";
			return false;
		}

		return true;
	}

	bool CompareTriFiles(const std::string& rel, const std::filesystem::path& aPath, const std::filesystem::path& bPath)
	{
		TriFile triA, triB;
		if (!triA.Read(PathUtil::PathToUtf8(aPath))) {
			std::cerr << "[FAIL] " << rel << ": unable to read TRI A\n";
			return false;
		}
		if (!triB.Read(PathUtil::PathToUtf8(bPath))) {
			std::cerr << "[FAIL] " << rel << ": unable to read TRI B\n";
			return false;
		}

		auto mapA = triA.GetMorphs();
		auto mapB = triB.GetMorphs();
		if (mapA.size() != mapB.size()) {
			std::cerr << "[FAIL] " << rel << ": TRI shape count mismatch (" << mapA.size() << " vs " << mapB.size() << ")\n";
			return false;
		}

		for (const auto& [shapeName, morphsA] : mapA) {
			auto itB = mapB.find(shapeName);
			if (itB == mapB.end()) {
				std::cerr << "[FAIL] " << rel << ": missing TRI shape '" << shapeName << "' in B\n";
				return false;
			}
			if (morphsA.size() != itB->second.size()) {
				std::cerr << "[FAIL] " << rel << " shape '" << shapeName << "': morph count mismatch\n";
				return false;
			}
			for (const auto& mA : morphsA) {
				auto mB = triB.GetMorph(shapeName, mA->name);
				if (!mB || mB->type != mA->type || mB->offsets.size() != mA->offsets.size()) {
					std::cerr << "[FAIL] " << rel << " morph '" << mA->name << "' mismatch\n";
					return false;
				}
				for (const auto& [idx, vecA] : mA->offsets) {
					auto offIt = mB->offsets.find(idx);
					if (offIt == mB->offsets.end()) {
						std::cerr << "[FAIL] " << rel << " morph '" << mA->name << "' missing vertex " << idx << "\n";
						return false;
					}
					const float d = (std::max)({
						std::abs(vecA.x - offIt->second.x),
						std::abs(vecA.y - offIt->second.y),
						std::abs(vecA.z - offIt->second.z) });
					if (d > 1e-3f) {
						std::cerr << "[FAIL] " << rel << " morph '" << mA->name << "' delta " << d << "\n";
						return false;
					}
				}
			}
		}

		return true;
	}

	int RunCompare(const std::filesystem::path& dirA, const std::filesystem::path& dirB)
	{
		const auto filesA = CollectFilesByRelPath(dirA);
		const auto filesB = CollectFilesByRelPath(dirB);

		if (filesA.empty()) {
			std::cerr << "Compare error: no .nif or .tri files found in " << PathUtil::PathToUtf8(dirA) << "\n";
			return 1;
		}

		bool allOk = true;
		for (const auto& [rel, pathA] : filesA) {
			auto itB = filesB.find(rel);
			if (itB == filesB.end()) {
				std::cerr << "[FAIL] Missing in B: " << rel << "\n";
				allOk = false;
				continue;
			}
			const auto ext = PathUtil::ToLowerAscii(PathUtil::PathToUtf8(pathA.extension()));
			if (ext == ".nif") {
				if (!CompareNifFiles(rel, pathA, itB->second)) {
					allOk = false;
				}
			} else if (ext == ".tri") {
				if (!CompareTriFiles(rel, pathA, itB->second)) {
					allOk = false;
				}
			}
		}

		for (const auto& [rel, _] : filesB) {
			if (!filesA.contains(rel)) {
				std::cerr << "[FAIL] Extra in B: " << rel << "\n";
				allOk = false;
			}
		}

		if (allOk) {
			std::cout << "[PASS] Compared " << filesA.size() << " file(s) with 0 mismatches.\n";
			return 0;
		}
		return 1;
	}
}

int main(int argc, char** argv)
{
	std::string projectPath;
	std::string outDir;
	std::string presetName;
	std::string bodySetName;
	std::vector<std::string> setNames;
	bool buildAll = false;
	bool buildTri = true;
	bool stampMarker = false;
	bool conformMode = false;
	std::string refSetName;
	std::string refOspFile;
	std::string inputNifPath;
	bool compareMode = false;
	std::string compareA;
	std::string compareB;

	for (int i = 1; i < argc; ++i) {
		const std::string arg = argv[i];
		if (arg == "--help" || arg == "-h") {
			PrintUsage();
			return 0;
		} else if (arg == "--project-path" && i + 1 < argc) {
			projectPath = argv[++i];
		} else if (arg == "--out-dir" && i + 1 < argc) {
			outDir = argv[++i];
		} else if (arg == "--set" && i + 1 < argc) {
			setNames.push_back(argv[++i]);
		} else if (arg == "--all") {
			buildAll = true;
		} else if (arg == "--preset" && i + 1 < argc) {
			presetName = argv[++i];
		} else if (arg == "--body-set" && i + 1 < argc) {
			bodySetName = argv[++i];
		} else if (arg == "--no-tri") {
			buildTri = false;
		} else if (arg == "--marker") {
			stampMarker = true;
		} else if (arg == "--conform") {
			conformMode = true;
		} else if (arg == "--ref-set" && i + 1 < argc) {
			refSetName = argv[++i];
		} else if (arg == "--ref-osp" && i + 1 < argc) {
			refOspFile = argv[++i];
		} else if (arg == "--input-nif" && i + 1 < argc) {
			inputNifPath = argv[++i];
		} else if (arg == "--compare" && i + 2 < argc) {
			compareMode = true;
			compareA = argv[++i];
			compareB = argv[++i];
		} else {
			std::cerr << "Unknown or incomplete argument: " << arg << "\n";
			PrintUsage();
			return 1;
		}
	}

	if (compareMode) {
		return RunCompare(PathUtil::Utf8Path(compareA), PathUtil::Utf8Path(compareB));
	}

	if (conformMode) {
		if (projectPath.empty() || outDir.empty() || refSetName.empty() || inputNifPath.empty()) {
			PrintUsage();
			return 1;
		}

		ProjectLocation loc;
		loc.projectPath = PathUtil::Utf8Path(projectPath);
		loc.found = std::filesystem::is_directory(loc.projectPath / "SliderSets");
		if (!loc.found) {
			std::cerr << "Invalid BodySlide project path (missing SliderSets): " << projectPath << "\n";
			return 1;
		}
		Catalog catalog;
		if (!catalog.Scan(loc)) {
			std::cerr << "Failed to scan catalog at: " << projectPath << "\n";
			return 1;
		}
		catalog.ResolveConflicts({}, outDir);

		const CatalogSetEntry* refEntry = catalog.FindSetByName(refSetName);
		CatalogSetEntry customEntry;
		if (!refEntry && !refOspFile.empty()) {
			customEntry.name = refSetName;
			customEntry.sourceFile = refOspFile;
			refEntry = &customEntry;
		}
		if (!refEntry) {
			std::cerr << "Reference SliderSet not found: " << refSetName << "\n";
			return 1;
		}

		const auto tRef0 = std::chrono::steady_clock::now();
		ConformReference ref;
		std::string refErr;
		if (!ConformReference::Load(*refEntry, loc.projectPath, ref, refErr)) {
			std::cerr << "Failed to load reference body: " << refErr << "\n";
			return 1;
		}
		const auto refMs = std::chrono::duration_cast<std::chrono::milliseconds>(
			std::chrono::steady_clock::now() - tRef0).count();
		std::cout << "[REF] Loaded '" << ref.setName << "' (" << ref.refShapeName << ", "
		          << ref.refGlobalVerts.size() << " verts, " << ref.sliders.size()
		          << " sliders) in " << refMs << " ms\n";

		const std::filesystem::path inPath = PathUtil::Utf8Path(inputNifPath);
		std::string normIn = PathUtil::NormalizeDataRelPath(inputNifPath);
		std::string stemRel = "meshes\\" + PathUtil::PathToUtf8(inPath.filename());
		const auto meshesPos = normIn.find("meshes\\");
		if (meshesPos != std::string::npos) {
			stemRel = normIn.substr(meshesPos);
		}
		if (stemRel.size() >= 6 && (stemRel.ends_with("_0.nif") || stemRel.ends_with("_1.nif"))) {
			stemRel.resize(stemRel.size() - 6);
		} else if (stemRel.size() >= 4 && stemRel.ends_with(".nif")) {
			stemRel.resize(stemRel.size() - 4);
		}

		auto readBytes = [](const std::filesystem::path& p) -> std::string {
			std::ifstream f(p, std::ios::in | std::ios::binary);
			if (!f.is_open()) {
				return {};
			}
			return std::string((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
		};

		std::string inLower = PathUtil::ToLowerAscii(inputNifPath);
		OutputNifLayout layout = OutputNifLayout::SingleNoSuffix;
		std::string memBig;
		std::string memSmall;
		if (inLower.ends_with("_0.nif") || inLower.ends_with("_1.nif")) {
			const std::string baseFs = inputNifPath.substr(0, inputNifPath.size() - 6);
			const std::filesystem::path p0 = PathUtil::Utf8Path(baseFs + "_0.nif");
			const std::filesystem::path p1 = PathUtil::Utf8Path(baseFs + "_1.nif");
			if (std::filesystem::is_regular_file(p0) && std::filesystem::is_regular_file(p1)) {
				layout = OutputNifLayout::GenWeights;
				memSmall = readBytes(p0);
				memBig = readBytes(p1);
			} else if (std::filesystem::is_regular_file(p0)) {
				layout = OutputNifLayout::SingleZeroOnly;
				memBig = readBytes(p0);
			} else {
				layout = OutputNifLayout::SingleOneOnly;
				memBig = readBytes(p1);
			}
		} else {
			layout = OutputNifLayout::SingleNoSuffix;
			memBig = readBytes(inPath);
		}

		ConformRequest creq;
		creq.outputStem = stemRel;
		creq.layout = layout;
		creq.dataDir = PathUtil::Utf8Path(outDir);
		creq.memNifBig = std::move(memBig);
		creq.memNifSmall = std::move(memSmall);
		creq.reference = &ref;
		creq.presets = &catalog.Presets();
		creq.presetName = presetName;
		creq.stampAutoSlideMarker = stampMarker;
		creq.fingerprint = stampMarker ? "cli-conform-fp" : "";
		creq.skipIfAlreadyMorphed = false;

		const auto tConf0 = std::chrono::steady_clock::now();
		auto conformed = AutoConform::ConformInMemory(creq);
		const auto confMs = std::chrono::duration_cast<std::chrono::milliseconds>(
			std::chrono::steady_clock::now() - tConf0).count();
		if (conformed.status != ConformInMemoryResult::Status::Ok) {
			std::cerr << "[FAIL] Conform failed: " << conformed.errorMessage << "\n";
			return 1;
		}

		CommitRequest wreq;
		wreq.dataDir = PathUtil::Utf8Path(outDir);
		wreq.outputStem = stemRel;
		wreq.genWeights = (conformed.layout == OutputNifLayout::GenWeights);
		wreq.explicitLayout = conformed.layout;
		wreq.allowForeignOverwrite = true;
		wreq.nifBig = &conformed.nifBig;
		wreq.nifSmall = (conformed.layout == OutputNifLayout::GenWeights) ? &conformed.nifSmall : nullptr;
		wreq.tri = conformed.hasTri ? &conformed.tri : nullptr;

		auto cres = Writer::CommitUnit(wreq);
		if (cres.status != CommitStatus::Ok) {
			std::cerr << "[FAIL] Commit failed: " << cres.errorMessage << "\n";
			return 1;
		}
		std::cout << "[CONFORMED] " << stemRel << " (" << conformed.conformedShapes << " shapes, "
		          << conformed.conformedSliders << " slider entries, " << cres.committedRelPaths.size()
		          << " files) in " << confMs << " ms\n";
		return 0;
	}

	if (projectPath.empty() || outDir.empty() || (!buildAll && setNames.empty())) {
		PrintUsage();
		return 1;
	}

	ProjectLocation loc;
	loc.projectPath = PathUtil::Utf8Path(projectPath);
	loc.found = std::filesystem::is_directory(loc.projectPath / "SliderSets");
	if (!loc.found) {
		std::cerr << "Invalid BodySlide project path (missing SliderSets): " << projectPath << "\n";
		return 1;
	}
	if (std::filesystem::is_regular_file(loc.projectPath / "BuildSelection.xml")) {
		loc.buildSelectionXmlPath = loc.projectPath / "BuildSelection.xml";
	}
	if (std::filesystem::is_regular_file(loc.projectPath / "BodySlide.xml")) {
		loc.bodySlideXmlPath = loc.projectPath / "BodySlide.xml";
	}

	Catalog catalog;
	if (!catalog.Scan(loc)) {
		std::cerr << "Failed to scan catalog at: " << projectPath << "\n";
		return 1;
	}
	catalog.ResolveConflicts({}, outDir);

	std::vector<const CatalogSetEntry*> targets;
	if (buildAll) {
		for (const auto& [_, entry] : catalog.WinnersByStem()) {
			targets.push_back(entry);
		}
	} else {
		for (const auto& name : setNames) {
			const auto* entry = catalog.FindSetByName(name);
			if (!entry) {
				std::cerr << "SliderSet not found: " << name << "\n";
				return 1;
			}
			targets.push_back(entry);
		}
	}

	const auto* bodySet = bodySetName.empty() ? nullptr : catalog.FindSetByName(bodySetName);
	if (!bodySetName.empty() && !bodySet) {
		std::cerr << "SliderSet not found: " << bodySetName << "\n";
		return 1;
	}

	std::size_t failed = 0;
	for (const auto* entry : targets) {
		BuildRequest req;
		req.setName = entry->name;
		req.sourceOspFile = entry->sourceFile;
		req.projectPath = projectPath;
		req.outputDataDir = outDir;
		req.presets = &catalog.Presets();
		req.presetName = presetName;
		req.buildSelection = &catalog.GetBuildSelection();
		req.buildTriMorphs = buildTri;
		req.stampAutoSlideMarker = stampMarker;
		if (bodySet) {
			req.sliderDefaults = Catalog::DefaultsToMatchBody(*entry, *bodySet, nullptr);
		}

		auto built = BuildPipeline::BuildInMemory(req);
		if (built.status != BuildInMemoryResult::Status::Ok) {
			std::cerr << "[FAIL] " << entry->name << ": " << built.errorMessage << "\n";
			++failed;
			continue;
		}

		CommitRequest creq;
		creq.dataDir = PathUtil::Utf8Path(outDir);
		creq.outputStem = entry->outputStem;
		creq.genWeights = built.genWeights;
		creq.allowForeignOverwrite = true;
		creq.nifBig = &built.nifBig;
		creq.nifSmall = built.genWeights ? &built.nifSmall : nullptr;
		creq.tri = built.hasTri ? &built.tri : nullptr;

		auto cres = Writer::CommitUnit(creq);
		if (cres.status != CommitStatus::Ok) {
			std::cerr << "[FAIL] " << entry->name << ": " << cres.errorMessage << "\n";
			++failed;
			continue;
		}
		std::cout << "[BUILT] " << entry->name << " -> " << entry->outputStem << "\n";
	}

	return failed == 0 ? 0 : 1;
}
