// SPDX-License-Identifier: GPL-3.0-or-later
#include <catch2/catch.hpp>

#include "SyntheticFixtures.h"
#include "bodyslide/AutoConform.h"
#include "core/BsaIndex.h"
#include "core/Catalog.h"
#include "core/Fingerprint.h"
#include "core/Manifest.h"
#include "core/PathUtil.h"
#include "core/Planner.h"
#include "core/ProjectLocator.h"
#include "core/Scheduler.h"
#include "core/Writer.h"

#include <NifFile.hpp>

#include <Windows.h>

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <string>
#include <vector>

using namespace AutoSlide;
using namespace AutoSlide::TestFixtures;

TEST_CASE("MO2 output mod resolution handles enabled, disabled, missing, case, and custom dirs", "[mo2][outputmod]")
{
	TempDir tmp("autoslide_mo2_res");
	const auto inst = tmp.path / "MO2";
	std::filesystem::create_directories(inst / "mods" / "AutoSlide Output");
	std::filesystem::create_directories(inst / "mods" / "CBBE");
	std::filesystem::create_directories(inst / "profiles" / "Default");

	REQUIRE(WriteTextFile(
		inst / "ModOrganizer.ini",
		"[General]\n"
		"selected_profile=@ByteArray(Default)\n"));

	REQUIRE(WriteTextFile(
		inst / "profiles" / "Default" / "modlist.txt",
		"+AutoSlide Output\n"
		"-Disabled Output\n"
		"+Enabled Missing Dir\n"
		"SomeSeparator_separator\n"
		"+CBBE\n"));

	// Exact match -> Enabled
	{
		const auto r = Catalog::ResolveMo2OutputModFromInstance(inst, "AutoSlide Output");
		REQUIRE(r.status == Mo2OutputModResult::Status::Enabled);
		REQUIRE(r.matchedModName == "AutoSlide Output");
		REQUIRE(r.profileName == "Default");
		REQUIRE(r.priorityRank == 0);
		REQUIRE(PathUtil::EqualsInsens(PathUtil::PathToUtf8(r.dir), PathUtil::PathToUtf8(inst / "mods" / "AutoSlide Output")));
	}

	// Case-insensitive match returns exact modlist casing
	{
		const auto r = Catalog::ResolveMo2OutputModFromInstance(inst, "autoslide output");
		REQUIRE(r.status == Mo2OutputModResult::Status::Enabled);
		REQUIRE(r.matchedModName == "AutoSlide Output");
	}

	// Disabled with '-' in modlist.txt
	{
		const auto r = Catalog::ResolveMo2OutputModFromInstance(inst, "Disabled Output");
		REQUIRE(r.status == Mo2OutputModResult::Status::DisabledInModlist);
	}

	// Not in modlist.txt
	{
		const auto r = Catalog::ResolveMo2OutputModFromInstance(inst, "NonExistent Mod");
		REQUIRE(r.status == Mo2OutputModResult::Status::NotInModlist);
	}

	// Enabled in modlist.txt but folder missing on disk
	{
		const auto r = Catalog::ResolveMo2OutputModFromInstance(inst, "Enabled Missing Dir");
		REQUIRE(r.status == Mo2OutputModResult::Status::DirMissing);
		REQUIRE(r.matchedModName == "Enabled Missing Dir");
	}

	// Non-MO2 directory
	{
		const auto r = Catalog::ResolveMo2OutputModFromInstance(tmp.path, "AutoSlide Output");
		REQUIRE(r.status == Mo2OutputModResult::Status::NoMo2Detected);
	}

	// Custom base_directory, mod_directory (%BASE_DIR%), overwrite_directory, and profiles_directory
	{
		const auto customInst = tmp.path / "MO2Custom";
		const auto customBase = tmp.path / "MO2Base";
		std::filesystem::create_directories(customInst);
		std::filesystem::create_directories(customBase / "CustomMods" / "Autoslide Output");
		std::filesystem::create_directories(customBase / "CustomProfiles" / "MyProfile");

		REQUIRE(WriteTextFile(
			customInst / "ModOrganizer.ini",
			"[General]\n"
			"selected_profile=@ByteArray(MyProfile)\n"
			"[Settings]\n"
			"base_directory=" + PathUtil::PathToUtf8(customBase) + "\n"
			"mod_directory=%BASE_DIR%/CustomMods\n"
			"overwrite_directory=%BASE_DIR%/CustomOverwrite\n"
			"profiles_directory=%BASE_DIR%/CustomProfiles\n"));

		REQUIRE(WriteTextFile(
			customBase / "CustomProfiles" / "MyProfile" / "modlist.txt",
			"+CBBE\n"
			"+Autoslide Output\n"));

		const auto r = Catalog::ResolveMo2OutputModFromInstance(customInst, "AutoSlide Output");
		REQUIRE(r.status == Mo2OutputModResult::Status::Enabled);
		REQUIRE(r.matchedModName == "Autoslide Output");
		REQUIRE(r.profileName == "MyProfile");
		REQUIRE(r.priorityRank == 1);
		REQUIRE(PathUtil::EqualsInsens(
			PathUtil::PathToUtf8(r.dir),
			PathUtil::PathToUtf8(customBase / "CustomMods" / "Autoslide Output")));
		REQUIRE(PathUtil::EqualsInsens(
			PathUtil::PathToUtf8(r.overwriteDir),
			PathUtil::PathToUtf8(customBase / "CustomOverwrite")));
	}

	// Overwrite is known whenever MO2 is, also when no output mod is wanted
	{
		const auto r = Catalog::ResolveMo2OutputModFromInstance(inst, "");
		REQUIRE(r.status == Mo2OutputModResult::Status::NotInModlist);
		REQUIRE(PathUtil::EqualsInsens(PathUtil::PathToUtf8(r.overwriteDir), PathUtil::PathToUtf8(inst / "overwrite")));
	}
}

TEST_CASE("A global MO2 instance that keeps its mods elsewhere is found", "[mo2][outputmod]")
{
	TempDir tmp("autoslide_mo2_global");
	const auto localAppData = tmp.path / "LocalAppData";
	const auto base = tmp.path / "Games" / "MO2";
	std::string baseSlashes = PathUtil::PathToUtf8(base);
	std::ranges::replace(baseSlashes, '\\', '/');

	REQUIRE(WriteTextFile(
		localAppData / "ModOrganizer" / "Skyrim SE" / "ModOrganizer.ini",
		"[General]\n"
		"selected_profile=@ByteArray(Padr\\xc3\\xa3o)\n"
		"[Settings]\n"
		"base_directory=" + baseSlashes + "\n"));
	REQUIRE(WriteTextFile(
		base / "profiles" / PathUtil::Utf8Path("Padr\xC3\xA3o") / "modlist.txt",
		"+CBBE\n"));
	const auto dataDir = base / "mods" / "CBBE";  // MO2 resolves Data\ files to this folder
	REQUIRE(WriteTextFile(
		dataDir / "CalienteTools" / "BodySlide" / "SliderSets" / "body.osp",
		MakeOsp("CBBE Body", "FemaleBody.nif", "meshes\\actors\\character\\character assets", "femalebody", "BodyShape", "FemaleBody.osd", "Breasts", "BodyShapeBreasts")));

	std::wstring oldLocalAppData(1024, L'\0');
	oldLocalAppData.resize(::GetEnvironmentVariableW(L"LOCALAPPDATA", oldLocalAppData.data(), static_cast<DWORD>(oldLocalAppData.size())));
	REQUIRE(::SetEnvironmentVariableW(L"LOCALAPPDATA", localAppData.c_str()));
	Catalog catalog;
	const bool scanned = catalog.Scan(ProjectLocator::Locate(dataDir, ""));
	::SetEnvironmentVariableW(L"LOCALAPPDATA", oldLocalAppData.c_str());

	REQUIRE(scanned);
	REQUIRE(catalog.Mo2ProfileName() == "Padr\xC3\xA3o");
	REQUIRE(catalog.AllSets().front().mo2ModName == "CBBE");
	REQUIRE(catalog.AllSets().front().mo2PriorityRank == 0);

	const auto r = catalog.ResolveMo2OutputMod("AutoSlide Output");
	REQUIRE(r.status == Mo2OutputModResult::Status::NotInModlist);
	REQUIRE(PathUtil::EqualsInsens(PathUtil::PathToUtf8(r.overwriteDir), PathUtil::PathToUtf8(base / "overwrite")));
}

TEST_CASE("Split dataDir vs outputDir builds and auto-conforms without mutating dataDir", "[planner][scheduler][outputmod]")
{
	TempDir tmp("autoslide_split_out");
	const auto dataDir = tmp.path / "Data";
	const auto outputDir = tmp.path / "AutoSlide Output";
	std::filesystem::create_directories(dataDir);
	std::filesystem::create_directories(outputDir);

	const auto bsDir = dataDir / "CalienteTools" / "BodySlide";
	const auto shapeDir = bsDir / "ShapeData" / "Test";
	std::filesystem::create_directories(bsDir / "SliderSets");
	std::filesystem::create_directories(shapeDir);

	// Reference body + BodySlide armor meshes & OSDs
	const std::vector<nifly::Vector3> verts = {
		{ 0.0f, 0.0f, 0.0f },
		{ 1.0f, 0.0f, 0.0f },
		{ 1.0f, 1.0f, 0.0f },
		{ 0.0f, 1.0f, 0.0f }
	};
	const std::vector<nifly::Triangle> tris = {
		{ 0, 1, 2 },
		{ 0, 2, 3 }
	};
	const std::vector<std::string> bones = { "NPC Spine2 [Spn2]" };

	REQUIRE(WriteSkinnedArmorNif(shapeDir / "FemaleBody.nif", "BodyShape", verts, tris, bones));
	REQUIRE(WriteSkinnedArmorNif(shapeDir / "Cuirass.nif", "CuirassShape", verts, tris, bones));

	std::unordered_map<std::uint16_t, nifly::Vector3> deltas = {
		{ 0, { 0.0f, 1.0f, 0.0f } },
		{ 1, { 0.0f, 1.0f, 0.0f } },
		{ 2, { 0.0f, 1.0f, 0.0f } },
		{ 3, { 0.0f, 1.0f, 0.0f } }
	};
	REQUIRE(WriteTestOsd(shapeDir / "FemaleBody.osd", { { "BodyShapeBreasts", deltas } }));
	REQUIRE(WriteTestOsd(shapeDir / "Cuirass.osd", { { "CuirassBreasts", deltas } }));

	REQUIRE(WriteTextFile(
		bsDir / "SliderSets" / "TestBody.osp",
		MakeOsp("CBBE Body", "FemaleBody.nif", "meshes\\actors\\character\\character assets", "femalebody", "BodyShape", "FemaleBody.osd", "Breasts", "BodyShapeBreasts")));
	REQUIRE(WriteTextFile(
		bsDir / "SliderSets" / "TestCuirass.osp",
		MakeOsp("Test Cuirass", "Cuirass.nif", "meshes\\armor\\test", "cuirass", "CuirassShape", "Cuirass.osd", "Breasts", "CuirassBreasts")));

	// Unmarked loose BodySlide armor in dataDir (simulating original armor mod)
	const std::filesystem::path dataCuirass0 = dataDir / "meshes" / "armor" / "test" / "cuirass_0.nif";
	const std::filesystem::path dataCuirass1 = dataDir / "meshes" / "armor" / "test" / "cuirass_1.nif";
	REQUIRE(WriteSkinnedArmorNif(dataCuirass0, "CuirassShape", verts, tris, bones));
	REQUIRE(WriteSkinnedArmorNif(dataCuirass1, "CuirassShape", verts, tris, bones));

	// Unmarked loose non-OSP armor in dataDir (eligible for Auto-Conform)
	const std::filesystem::path dataCoat0 = dataDir / "meshes" / "armor" / "nonosp" / "coat_0.nif";
	const std::filesystem::path dataCoat1 = dataDir / "meshes" / "armor" / "nonosp" / "coat_1.nif";
	REQUIRE(WriteSkinnedArmorNif(dataCoat0, "CoatShape", verts, tris, bones));
	REQUIRE(WriteSkinnedArmorNif(dataCoat1, "CoatShape", verts, tris, bones));

	const std::string origCuirass0 = ReadBytes(dataCuirass0);
	const std::string origCuirass1 = ReadBytes(dataCuirass1);
	const std::string origCoat0 = ReadBytes(dataCoat0);
	const std::string origCoat1 = ReadBytes(dataCoat1);

	const auto loc = ProjectLocator::Locate(dataDir, "");
	REQUIRE(loc.found);
	Catalog catalog;
	REQUIRE(catalog.Scan(loc));
	catalog.ResolveConflicts({}, PathUtil::PathToUtf8(dataDir));

	const auto* femaleWinner = catalog.FindWinnerByStem("meshes\\actors\\character\\character assets\\femalebody");
	REQUIRE(femaleWinner != nullptr);
	const std::string femaleRefFp = Fingerprint::ComputeReferenceBodyFingerprint(*femaleWinner, loc.projectPath);

	BsaIndex bsaIndex;
	Manifest manifest;

	const std::string bodyStem = "meshes\\actors\\character\\character assets\\femalebody";
	const std::string cuirassStem = "meshes\\armor\\test\\cuirass";
	const std::string coatStem = "meshes\\armor\\nonosp\\coat";
	const std::unordered_set<std::string> referencedStems = { bodyStem, cuirassStem, coatStem };
	const std::unordered_map<std::string, ArmaStemMeta> stemMeta = {
		{ coatStem, ArmaStemMeta{ true, false, false, false, true, 0x00000004u } }
	};

	PlannerConfig pcfg;
	pcfg.dataDir = dataDir;
	pcfg.outputDir = outputDir;
	pcfg.projectPath = loc.projectPath;
	pcfg.buildTriMorphs = true;
	pcfg.looseFilePolicy = LooseFilePolicy::All;
	pcfg.autoConform = true;
	pcfg.femaleRefSetName = femaleWinner->name;
	pcfg.femaleRefFp = femaleRefFp;
	pcfg.femaleRefSliders = &femaleWinner->sliderNames;

	auto plan = Planner::Plan(catalog, bsaIndex, manifest, pcfg, referencedStems, nullptr, &stemMeta);
	REQUIRE(plan.units.size() == 3);

	SchedulerConfig scfg;
	scfg.dataDir = dataDir;
	scfg.outputDir = outputDir;
	scfg.projectPath = loc.projectPath;
	scfg.presets = &catalog.Presets();
	scfg.buildSelection = &catalog.GetBuildSelection();
	scfg.buildTriMorphs = true;
	scfg.stampAutoSlideMarker = true;
	scfg.numThreads = 2;
	scfg.femaleRefBody = femaleWinner;

	Scheduler sched;
	sched.Start(
		scfg,
		std::move(plan.units),
		[&](const UnitOutcome& out) {
			REQUIRE(out.success);
			manifest.Upsert(out.outputStem, ManifestEntry{
				out.setName,
				"",
				out.fingerprint,
				"",
				out.committedRelPaths,
				"2026-12-12T00:00:00Z",
				out.committedFileStamps
			});
		});
	REQUIRE(sched.WaitSlice(std::chrono::seconds(30)));
	sched.Join();

	const auto manifestPath = outputDir / "SKSE" / "Plugins" / "AutoSlide" / "manifest.json";
	REQUIRE(manifest.SaveAtomic(manifestPath));

	// Outputs must exist solely in outputDir
	REQUIRE(std::filesystem::is_regular_file(outputDir / "meshes" / "actors" / "character" / "character assets" / "femalebody_0.nif"));
	REQUIRE(std::filesystem::is_regular_file(outputDir / "meshes" / "actors" / "character" / "character assets" / "femalebody.tri"));
	REQUIRE(std::filesystem::is_regular_file(outputDir / "meshes" / "armor" / "test" / "cuirass_0.nif"));
	REQUIRE(std::filesystem::is_regular_file(outputDir / "meshes" / "armor" / "test" / "cuirass_1.nif"));
	REQUIRE(std::filesystem::is_regular_file(outputDir / "meshes" / "armor" / "test" / "cuirass.tri"));
	REQUIRE(std::filesystem::is_regular_file(outputDir / "meshes" / "armor" / "nonosp" / "coat_0.nif"));
	REQUIRE(std::filesystem::is_regular_file(outputDir / "meshes" / "armor" / "nonosp" / "coat_1.nif"));
	REQUIRE(std::filesystem::is_regular_file(outputDir / "meshes" / "armor" / "nonosp" / "coat.tri"));

	// Source files in dataDir must remain 100% untouched; no .tri or manifest written to dataDir
	REQUIRE(ReadBytes(dataCuirass0) == origCuirass0);
	REQUIRE(ReadBytes(dataCuirass1) == origCuirass1);
	REQUIRE(ReadBytes(dataCoat0) == origCoat0);
	REQUIRE(ReadBytes(dataCoat1) == origCoat1);
	REQUIRE(!std::filesystem::exists(dataDir / "meshes" / "armor" / "test" / "cuirass.tri"));
	REQUIRE(!std::filesystem::exists(dataDir / "meshes" / "armor" / "nonosp" / "coat.tri"));
	REQUIRE(!std::filesystem::exists(dataDir / "SKSE" / "Plugins" / "AutoSlide" / "manifest.json"));

	// Repeat PlanStage1 hits manifest fast-path against outputDir -> 0 units queued
	{
		Manifest reloaded;
		REQUIRE(reloaded.Load(manifestPath));
		auto stage1Repeat = Planner::PlanStage1(catalog, bsaIndex, reloaded, pcfg, referencedStems, &stemMeta);
		REQUIRE(stage1Repeat.partial.units.empty());
		REQUIRE(stage1Repeat.pendingBsaProbes.empty());
		REQUIRE(stage1Repeat.partial.skipped.size() == 3);
		for (const auto& s : stage1Repeat.partial.skipped) {
			REQUIRE(s.reason == SkipReason::UpToDate);
		}
	}

	// Foreign file policies still respect foreign files in dataDir when splitOutput is active
	{
		Manifest emptyManifest;
		PlannerConfig protectCfg = pcfg;
		protectCfg.looseFilePolicy = LooseFilePolicy::Protect;
		// Remove outputDir cuirass & coat so we specifically test dataDir foreign protection
		std::filesystem::remove_all(outputDir / "meshes" / "armor");
		auto stage1Protect = Planner::PlanStage1(catalog, bsaIndex, emptyManifest, protectCfg, referencedStems, &stemMeta);
		bool sawCuirassForeign = false;
		bool sawCoatForeign = false;
		for (const auto& s : stage1Protect.partial.skipped) {
			if (s.outputStem == cuirassStem && s.reason == SkipReason::ForeignFile) {
				sawCuirassForeign = true;
			}
			if (s.outputStem == coatStem && s.reason == SkipReason::ForeignFile) {
				sawCoatForeign = true;
			}
		}
		REQUIRE(sawCuirassForeign);
		REQUIRE(sawCoatForeign);
	}

	// Unmorphed policy skips author-morphed loose NIF in dataDir, builds unmorphed loose NIF into outputDir
	{
		const std::filesystem::path dataMorphed0 = dataDir / "meshes" / "armor" / "test" / "cuirass_0.nif";
		const std::filesystem::path dataMorphed1 = dataDir / "meshes" / "armor" / "test" / "cuirass_1.nif";
		const std::filesystem::path dataMorphedTri = dataDir / "meshes" / "armor" / "test" / "cuirass.tri";
		REQUIRE(WriteSkinnedArmorNif(dataMorphed0, "CuirassShape", verts, tris, bones, "armor\\test\\cuirass.tri"));
		REQUIRE(WriteSkinnedArmorNif(dataMorphed1, "CuirassShape", verts, tris, bones, "armor\\test\\cuirass.tri"));
		REQUIRE(WriteTextFile(dataMorphedTri, "PIRT"));

		Manifest emptyManifest;
		PlannerConfig unmorphedCfg = pcfg;
		unmorphedCfg.looseFilePolicy = LooseFilePolicy::Unmorphed;
		auto stage1Unmorphed = Planner::PlanStage1(catalog, bsaIndex, emptyManifest, unmorphedCfg, referencedStems, &stemMeta);

		bool cuirassSkippedForeign = false;
		for (const auto& s : stage1Unmorphed.partial.skipped) {
			if (s.outputStem == cuirassStem && s.reason == SkipReason::ForeignFile) {
				cuirassSkippedForeign = true;
			}
		}
		bool coatQueued = false;
		for (const auto& u : stage1Unmorphed.partial.units) {
			if (u.outputStem == coatStem) {
				coatQueued = true;
			}
		}
		REQUIRE(cuirassSkippedForeign);
		REQUIRE(coatQueued);
	}
}

TEST_CASE("sOutputPath takes Windows and Linux paths", "[settings]")
{
	REQUIRE(PathUtil::PathFromSetting("D:\\Mods\\AutoSlide Output") == std::filesystem::path(L"D:\\Mods\\AutoSlide Output"));
	REQUIRE(PathUtil::PathFromSetting("\"D:\\Mods\\Out\"") == std::filesystem::path(L"D:\\Mods\\Out"));
	// Outside Wine there is no converter, so the default Z: drive is used.
	REQUIRE(PathUtil::PathFromSetting("/home/me/Mods/AutoSlide Output") == std::filesystem::path(L"Z:\\home\\me\\Mods\\AutoSlide Output"));
}
