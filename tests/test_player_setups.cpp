// SPDX-License-Identifier: GPL-3.0-or-later
#include <catch2/catch.hpp>

#include "SyntheticFixtures.h"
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

#include <algorithm>
#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <future>
#include <string>
#include <thread>
#include <vector>

using namespace AutoSlide;
using namespace AutoSlide::TestFixtures;

namespace
{
	const std::string& kBody = kFemaleBodyStem;
	const std::string kCuirass = "meshes\\armor\\test\\cuirass";  // has a BodySlide project
	const std::string kCoat = "meshes\\armor\\nonosp\\coat";      // does not
	const std::string kWig = "meshes\\hair\\wig";
	const std::string kNewWig = "meshes\\a wig\\withoutmesh";

	const std::vector<nifly::Vector3> kVerts = { { 0.0f, 0.0f, 0.0f }, { 1.0f, 0.0f, 0.0f }, { 1.0f, 1.0f, 0.0f }, { 0.0f, 1.0f, 0.0f } };
	const std::vector<nifly::Triangle> kTris = { { 0, 1, 2 }, { 0, 2, 3 } };
	const std::vector<std::string> kBones = { "NPC Spine2 [Spn2]" };

	// A small load order: body, armor with and without BodySlide files, and two wigs. Everything but the
	// second wig also ships plain loose meshes. The Breasts slider moves each vertex by +1 on Y.
	struct Scene
	{
		TempDir tmp{ "scene" };
		std::filesystem::path dataDir = tmp.path / "Data";
		std::filesystem::path outputDir;  // empty = write to Data\ like on Vortex or a manual install

		Catalog catalog;
		BsaIndex bsaIndex;
		Manifest manifest;
		PlannerConfig pcfg;
		SchedulerConfig scfg;
		std::unordered_set<std::string> referenced = { kBody, kCuirass, kCoat, kWig, kNewWig };
		std::unordered_map<std::string, ArmaStemMeta> stemMeta = {
			{ kBody, ArmaStemMeta{ true, false, false, false, true, 1u << 2 } },
			{ kCuirass, ArmaStemMeta{ true, false, false, false, true, 1u << 2 } },
			{ kCoat, ArmaStemMeta{ true, false, false, false, true, 1u << 2 } },
			{ kWig, ArmaStemMeta{ true, false, false, false, true, (1u << 1) | (1u << 11) } },
			{ kNewWig, ArmaStemMeta{ true, false, false, false, true, 1u << 1 } }
		};

		explicit Scene(bool separateOutput)
		{
			const auto bsDir = dataDir / "CalienteTools" / "BodySlide";
			const auto shapeDir = bsDir / "ShapeData" / "Test";
			const std::unordered_map<std::uint16_t, nifly::Vector3> up = {
				{ 0, { 0.0f, 1.0f, 0.0f } }, { 1, { 0.0f, 1.0f, 0.0f } }, { 2, { 0.0f, 1.0f, 0.0f } }, { 3, { 0.0f, 1.0f, 0.0f } }
			};
			for (const auto& [name, stem] : { std::pair{ std::string("Body"), kBody }, { "Cuirass", kCuirass }, { "Wig", kWig }, { "NewWig", kNewWig } }) {
				REQUIRE(WriteSkinnedArmorNif(shapeDir / (name + ".nif"), name + "Shape", kVerts, kTris, kBones));
				REQUIRE(WriteTestOsd(shapeDir / (name + ".osd"), { { name + "Breasts", up } }));
				const auto slash = stem.find_last_of('\\');
				REQUIRE(WriteTextFile(
					bsDir / "SliderSets" / (name + ".osp"),
					MakeOsp(name, name + ".nif", stem.substr(0, slash), stem.substr(slash + 1), name + "Shape", name + ".osd", "Breasts", name + "Breasts")));
			}
			REQUIRE(WriteTextFile(bsDir / "SliderPresets" / "presets.xml", R"(<?xml version="1.0" encoding="UTF-8"?>
<SliderPresets>
  <Preset name="Curvy" set="Body"><Group name="Test"/><SetSlider name="Breasts" size="big" value="100"/><SetSlider name="Breasts" size="small" value="100"/></Preset>
  <Preset name="Slim" set="Body"><Group name="Test"/><SetSlider name="Breasts" size="big" value="50"/><SetSlider name="Breasts" size="small" value="50"/></Preset>
</SliderPresets>)"));

			for (const auto& [stem, shape] : { std::pair{ kBody, "BodyShape" }, { kCuirass, "CuirassShape" }, { kCoat, "CoatShape" }, { kWig, "WigShape" } }) {
				REQUIRE(WriteSkinnedArmorNif(dataDir / (stem + "_0.nif"), shape, kVerts, kTris, kBones));
				REQUIRE(WriteSkinnedArmorNif(dataDir / (stem + "_1.nif"), shape, kVerts, kTris, kBones));
			}

			const auto loc = ProjectLocator::Locate(dataDir, "");
			REQUIRE(loc.found);
			REQUIRE(catalog.Scan(loc));
			catalog.ResolveConflicts({}, PathUtil::PathToUtf8(dataDir));
			const auto* body = catalog.FindWinnerByStem(kBody);
			REQUIRE(body != nullptr);

			if (separateOutput) {
				outputDir = tmp.path / "AutoSlide Output";
			}
			pcfg.dataDir = scfg.dataDir = dataDir;
			pcfg.outputDir = scfg.outputDir = outputDir;
			pcfg.projectPath = scfg.projectPath = loc.projectPath;
			pcfg.femaleRefSetName = body->name;
			pcfg.femaleRefFp = Fingerprint::ComputeReferenceBodyFingerprint(*body, loc.projectPath);
			pcfg.femaleRefSliders = &body->sliderNames;
			scfg.backupDir = OutDir() / "SKSE" / "Plugins" / "AutoSlide" / "Backup";
			scfg.presets = &catalog.Presets();
			scfg.buildSelection = &catalog.GetBuildSelection();
			scfg.femaleRefBody = body;
		}

		const std::filesystem::path& OutDir() const { return outputDir.empty() ? dataDir : outputDir; }

		void SetPreset(const std::string& name) { pcfg.presetName = name; }

		PlanResult Plan() const { return Planner::Plan(catalog, bsaIndex, manifest, pcfg, referenced, {}, &stemMeta); }

		// One full game session: plan, build, and keep the manifest like the plugin does.
		std::unordered_map<std::string, UnitOutcome> Play()
		{
			auto plan = Plan();
			for (auto& r : plan.recovered) {
				manifest.Upsert(r.outputStem, r.entry);
			}
			std::mutex mutex;
			std::unordered_map<std::string, UnitOutcome> outcomes;
			Scheduler sched;
			sched.Start(scfg, std::move(plan.units), [&](const UnitOutcome& out) {
				std::lock_guard<std::mutex> lock(mutex);
				if (out.success) {
					manifest.Upsert(out.outputStem, ManifestEntry{
						out.setName, "", out.fingerprint, out.presetName, out.committedRelPaths, "", out.committedFileStamps, out.keptInstalled });
				}
				outcomes.emplace(out.outputStem, out);
			});
			REQUIRE(sched.WaitSlice(std::chrono::seconds(30)));
			sched.Join();
			for (const auto& [stem, out] : outcomes) {
				INFO(stem << ": " << out.errorMessage);
				REQUIRE(out.success);
			}
			return outcomes;
		}

		// What a batch build in BodySlide itself leaves behind: same meshes in Data\, no AutoSlide marker.
		void BatchBuildInBodySlide(const std::string& preset)
		{
			auto planCfg = pcfg;
			planCfg.outputDir.clear();
			planCfg.presetName = preset;
			planCfg.autoConform = false;
			auto buildCfg = scfg;
			buildCfg.outputDir.clear();
			buildCfg.backupDir.clear();
			buildCfg.stampAutoSlideMarker = false;
			auto plan = Planner::Plan(catalog, bsaIndex, Manifest{}, planCfg, referenced, {}, &stemMeta);
			Scheduler sched;
			sched.Start(buildCfg, std::move(plan.units));
			REQUIRE(sched.WaitSlice(std::chrono::seconds(30)));
			sched.Join();
			REQUIRE(sched.GetProgress().failed == 0);
			REQUIRE(Writer::ReadAutoSlideMarker(dataDir / (kCuirass + "_1.nif")).ownership == FileOwnership::Foreign);
		}
	};

	// Y of the first vertex: 0 in the original meshes, +1 per 100% of the Breasts slider.
	float FirstVertexY(const std::filesystem::path& nifPath)
	{
		nifly::NifFile nif;
		std::ifstream in(nifPath, std::ios::binary);
		REQUIRE(nif.Load(in) == 0);
		std::vector<nifly::Vector3> verts;
		REQUIRE(nif.GetVertsForShape(nif.GetShapes().at(0), verts));
		return verts.at(0).y;
	}
}

TEST_CASE("Armor without BodySlide files is not queued behind the rest and wigs come last", "[planner][order]")
{
	Scene scene(true);
	const auto plan = scene.Plan();

	std::vector<std::string> order;
	for (const auto& u : plan.units) {
		order.push_back(u.outputStem);
	}
	REQUIRE(order == std::vector<std::string>{ kBody, kCoat, kCuirass, kNewWig, kWig });
	REQUIRE(plan.units[1].kind == UnitKind::AutoConform);
	// A wig without any mesh would be invisible until it is built, so a loading save waits for it too.
	REQUIRE(plan.units[3].priority == kPriorityNewHair);
	REQUIRE(plan.units[3].priority <= kLastGatedPriority);
	REQUIRE(plan.units[4].priority > kLastGatedPriority);
}

TEST_CASE("A loading save waits for every armor but not for wigs that already have a mesh", "[scheduler][gate]")
{
	Scene scene(true);
	std::promise<void> finishWigs;
	const auto wigsMayFinish = finishWigs.get_future().share();
	std::atomic<int> recorded{ 0 };

	Scheduler sched;
	sched.Start(scene.scfg, scene.Plan().units, [&](const UnitOutcome& out) {
		if (out.priority == kPriorityHair) {
			wigsMayFinish.wait();
		}
		++recorded;
	});
	const bool armorDone = sched.WaitGated(std::chrono::seconds(30));
	const auto atLoad = sched.GetProgress();
	const int recordedAtLoad = recorded;
	const bool gatedWorkLeft = sched.HasGatedWork();
	const bool idleAtLoad = sched.IsIdle();
	finishWigs.set_value();

	REQUIRE(armorDone);
	REQUIRE_FALSE(gatedWorkLeft);
	REQUIRE_FALSE(idleAtLoad);
	REQUIRE(atLoad.gatedTotal == 4);
	REQUIRE(atLoad.gatedCompleted == 4);
	REQUIRE(atLoad.completed == 4);
	REQUIRE(recordedAtLoad == 4);  // every result was on record before the save was let through

	REQUIRE(sched.WaitSlice(std::chrono::seconds(30)));
	REQUIRE(sched.GetProgress().succeeded == 5);
}

TEST_CASE("Scheduler respects a lowered worker limit", "[scheduler]")
{
	Scene scene(true);
	scene.scfg.numThreads = 4;
	std::atomic<int> active{ 0 };
	std::atomic<int> mostActive{ 0 };

	Scheduler sched;
	sched.SetWorkerLimit(1);
	sched.Start(scene.scfg, scene.Plan().units, [&](const UnitOutcome&) {
		const int now = ++active;
		mostActive = (std::max)(mostActive.load(), now);
		std::this_thread::sleep_for(std::chrono::milliseconds(10));
		--active;
	});
	REQUIRE(sched.WaitSlice(std::chrono::seconds(30)));
	REQUIRE(sched.GetProgress().succeeded == 5);
	REQUIRE(mostActive == 1);
}

TEST_CASE("Work finished before the game was closed is not repeated", "[planner][recovery]")
{
	Scene scene(true);
	REQUIRE(scene.Play().size() == 5);

	SECTION("manifest never saved")
	{
		scene.manifest.Clear();
		auto plan = scene.Plan();
		REQUIRE(plan.units.empty());
		REQUIRE(plan.recovered.size() == 5);

		scene.Play();
		plan = scene.Plan();
		REQUIRE(plan.units.empty());
		REQUIRE(plan.recovered.empty());  // back on record, so not even inspected again
	}

	SECTION("closed between the files of one armor")
	{
		scene.manifest.Clear();
		std::filesystem::remove(scene.outputDir / (kCuirass + "_0.nif"));
		std::filesystem::remove(scene.outputDir / (kCuirass + "_1.nif"));
		std::filesystem::remove(scene.outputDir / (kCoat + "_1.nif"));

		const auto outcomes = scene.Play();
		REQUIRE(outcomes.size() == 2);
		REQUIRE(outcomes.contains(kCuirass));
		REQUIRE(outcomes.contains(kCoat));
		REQUIRE(scene.Plan().units.empty());
	}
}

TEST_CASE("Meshes the player already built in BodySlide are left alone when they match", "[scheduler][keep]")
{
	Scene scene(true);

	SECTION("same shape and morphs")
	{
		scene.BatchBuildInBodySlide("");
		const std::string ownCuirass = ReadBytes(scene.dataDir / (kCuirass + "_1.nif"));

		const auto outcomes = scene.Play();
		REQUIRE(outcomes.at(kBody).keptInstalled);
		REQUIRE(outcomes.at(kCuirass).keptInstalled);
		REQUIRE_FALSE(outcomes.at(kCoat).keptInstalled);
		REQUIRE_FALSE(std::filesystem::exists(scene.outputDir / (kBody + "_1.nif")));
		REQUIRE_FALSE(std::filesystem::exists(scene.outputDir / (kCuirass + "_1.nif")));
		REQUIRE(std::filesystem::exists(scene.outputDir / (kCoat + "_1.nif")));
		REQUIRE(ReadBytes(scene.dataDir / (kCuirass + "_1.nif")) == ownCuirass);

		// Remembered across launches, until the player's mesh changes or disappears
		const auto manifestPath = scene.outputDir / "manifest.json";
		REQUIRE(scene.manifest.SaveAtomic(manifestPath));
		REQUIRE(scene.manifest.Load(manifestPath));
		REQUIRE(scene.Plan().units.empty());

		std::filesystem::remove(scene.dataDir / (kCuirass + "_0.nif"));
		std::filesystem::remove(scene.dataDir / (kCuirass + "_1.nif"));
		const auto afterRemoval = scene.Play();
		REQUIRE(afterRemoval.size() == 1);
		REQUIRE_FALSE(afterRemoval.at(kCuirass).keptInstalled);
		REQUIRE(std::filesystem::exists(scene.outputDir / (kCuirass + "_1.nif")));
	}

	SECTION("built with another preset")
	{
		scene.BatchBuildInBodySlide("Curvy");
		const auto outcomes = scene.Play();
		REQUIRE_FALSE(outcomes.at(kBody).keptInstalled);
		REQUIRE_FALSE(outcomes.at(kBody).installedDetail.empty());
		REQUIRE(FirstVertexY(scene.outputDir / (kBody + "_1.nif")) == Approx(0.0f).margin(1e-4));
		REQUIRE(FirstVertexY(scene.dataDir / (kBody + "_1.nif")) == Approx(1.0f).margin(1e-4));
	}

	SECTION("same preset in AutoSlide.ini")
	{
		scene.BatchBuildInBodySlide("Curvy");
		scene.SetPreset("Curvy");
		REQUIRE(scene.Play().at(kBody).keptInstalled);
	}

	SECTION("without morphs")
	{
		scene.BatchBuildInBodySlide("");
		std::filesystem::remove(scene.dataDir / (kCuirass + ".tri"));
		const auto outcomes = scene.Play();
		REQUIRE(outcomes.at(kBody).keptInstalled);
		REQUIRE_FALSE(outcomes.at(kCuirass).keptInstalled);
		REQUIRE(std::filesystem::exists(scene.outputDir / (kCuirass + ".tri")));
	}
}

TEST_CASE("sPreset decides between the neutral shape, a preset and the player's own body", "[catalog][preset]")
{
	Scene scene(true);
	const auto choose = [&](const std::string& setting, const std::string& bodyStem = kFemaleBodyStem) {
		return scene.catalog.ChoosePresetBySetting(setting, Catalog::FindInGameBodyMod(scene.dataDir), bodyStem);
	};

	// nullopt = follow the body
	REQUIRE_FALSE(choose("auto"));
	REQUIRE_FALSE(choose("@body"));
	REQUIRE_FALSE(choose("Curvvy"));
	REQUIRE(choose("")->name.empty());
	REQUIRE(choose("slim")->name == "Slim");

	SECTION("BodyGen")
	{
		const auto bodyGenDir = scene.dataDir / "meshes" / "actors" / "character" / "BodyGenData";
		std::filesystem::create_directories(bodyGenDir / "Empty.esp");
		REQUIRE_FALSE(choose("auto"));
		REQUIRE(WriteTextFile(bodyGenDir / "Some Mod.esp" / "morphs.ini", "All|Female=Curvy"));
		REQUIRE(choose("auto")->name.empty());
	}

	SECTION("OBody NG")
	{
		REQUIRE(WriteTextFile(scene.dataDir / "SKSE" / "Plugins" / "OBody.dll", ""));
		REQUIRE(choose("auto")->name.empty());
		REQUIRE(choose("auto")->reason.contains("OBody NG"));
		REQUIRE(choose("Curvvy")->name.empty());
		REQUIRE_FALSE(choose("@body"));
		REQUIRE(choose("slim")->name == "Slim");
	}

	SECTION("a preset made for women leaves men alone")
	{
		const auto bsDir = scene.dataDir / "CalienteTools" / "BodySlide";
		REQUIRE(WriteTextFile(
			bsDir / "SliderSets" / "MaleBody.osp",
			MakeOsp("MaleBody", "Body.nif", "meshes\\actors\\character\\character assets", "malebody", "BodyShape", "Body.osd", "Breasts", "BodyBreasts")));
		REQUIRE(WriteTextFile(bsDir / "SliderGroups" / "groups.xml",
			R"(<SliderGroups><Group name="Test"><Member name="Body"/></Group><Group name="Men"><Member name="MaleBody"/></Group></SliderGroups>)"));
		REQUIRE(WriteTextFile(bsDir / "SliderPresets" / "men.xml",
			R"(<SliderPresets><Preset name="Strong" set="MaleBody"><Group name="Men"/></Preset><Preset name="Odd" set="Other"><Group name="Other"/></Preset></SliderPresets>)"));
		REQUIRE(scene.catalog.Scan(ProjectLocator::Locate(scene.dataDir, "")));

		REQUIRE(choose("Curvy")->name == "Curvy");
		REQUIRE_FALSE(choose("Curvy", kMaleBodyStem));
		REQUIRE(choose("Strong", kMaleBodyStem)->name == "Strong");
		REQUIRE_FALSE(choose("Strong"));
		// A preset in neither body's groups was still named on purpose
		REQUIRE(choose("Odd")->name == "Odd");
		REQUIRE(choose("Odd", kMaleBodyStem)->name == "Odd");
	}
}

TEST_CASE("Armor follows the player's own body without any setup", "[installedbody][preset]")
{
	Scene scene(true);
	const auto bodySlideXml = scene.dataDir / "CalienteTools" / "BodySlide" / "BodySlide.xml";
	const auto now = std::filesystem::file_time_type::clock::now();
	// What the plugin does at startup with sPreset=auto and no mod that reshapes bodies in game.
	const auto startGame = [&] {
		REQUIRE(scene.catalog.Scan(ProjectLocator::Locate(scene.dataDir, "")));
		const auto installed = InspectInstalledBody(scene.catalog, scene.manifest, scene.dataDir, scene.pcfg.projectPath, kBody, true);
		const auto preset = scene.catalog.ChoosePresetOfBody(kBody, "", installed);
		scene.catalog.ResolveConflicts({}, "", { { kBody, installed } });
		const auto* body = scene.catalog.FindWinnerByStem(kBody);
		scene.scfg.femaleRefBody = body;
		scene.pcfg.femaleRefSliders = &body->sliderNames;
		scene.SetPreset(preset.name);
		return scene.Play();
	};
	const auto expectShape = [&](float y) {
		for (const auto& stem : { kCuirass, kCoat }) {
			INFO(stem);
			REQUIRE(FirstVertexY(scene.OutDir() / (stem + "_1.nif")) == Approx(y).margin(1e-3));
		}
	};
	// MO2 shows the output mod's files in Data\ from the next launch on.
	const auto showOutputInData = [&](const std::string& stem) {
		for (const auto* suffix : { "_0.nif", "_1.nif", ".tri" }) {
			std::filesystem::copy_file(scene.outputDir / (stem + suffix), scene.dataDir / (stem + suffix), std::filesystem::copy_options::overwrite_existing);
			std::filesystem::last_write_time(scene.dataDir / (stem + suffix), std::filesystem::last_write_time(scene.outputDir / (stem + suffix)));
		}
	};

	// The ready-made body of an installer: curvy, no morphs. BodySlide was once used with another preset.
	const std::vector<nifly::Vector3> curvy = { { 0.0f, 1.02f, 0.0f }, { 1.0f, 1.0f, 0.0f }, { 1.0f, 2.0f, 0.0f }, { 0.0f, 2.0f, 0.0f } };
	REQUIRE(WriteSkinnedArmorNif(scene.dataDir / (kBody + "_0.nif"), "BodyShape", curvy, kTris, kBones));
	REQUIRE(WriteSkinnedArmorNif(scene.dataDir / (kBody + "_1.nif"), "BodyShape", curvy, kTris, kBones));
	REQUIRE(WriteTextFile(bodySlideXml, "<BodySlideConfig><SelectedPreset>Slim</SelectedPreset></BodySlideConfig>"));
	std::filesystem::last_write_time(bodySlideXml, now - std::chrono::hours(24));

	REQUIRE(startGame().size() == 5);
	REQUIRE(FirstVertexY(scene.outputDir / (kBody + "_1.nif")) == Approx(1.0f).margin(1e-3));
	expectShape(1.0f);

	// Next launch: the body is AutoSlide's own now. It keeps its shape instead of switching to "Slim".
	showOutputInData(kBody);
	REQUIRE(startGame().empty());

	SECTION("another preset is picked in BodySlide")
	{
		std::filesystem::last_write_time(bodySlideXml, now + std::chrono::hours(1));
		REQUIRE(startGame().size() == 5);
		expectShape(0.5f);
		REQUIRE(FirstVertexY(scene.outputDir / (kBody + "_1.nif")) == Approx(0.5f).margin(1e-3));
	}

	SECTION("the body is replaced by one built in BodySlide")
	{
		std::filesystem::last_write_time(bodySlideXml, now + std::chrono::hours(1));
		REQUIRE(WriteSkinnedArmorNif(scene.dataDir / (kBody + "_0.nif"), "BodyShape", kVerts, kTris, kBones));
		REQUIRE(WriteSkinnedArmorNif(scene.dataDir / (kBody + "_1.nif"), "BodyShape", kVerts, kTris, kBones));
		REQUIRE(startGame().size() == 5);
		expectShape(0.0f);
	}
}

TEST_CASE("bBuildBody=false leaves body meshes out", "[planner][body]")
{
	Scene scene(true);
	scene.pcfg.buildBody = false;
	const auto plan = scene.Plan();
	REQUIRE(plan.units.size() == 4);
	REQUIRE(plan.units.front().outputStem == kCoat);
	REQUIRE(std::ranges::count(plan.skipped, SkipReason::BodyDisabled, &SkippedUnit::reason) == 1);

	// The log warns when armor is then built for another shape than the body the player keeps
	REQUIRE(plan.foreignBodyChecks.size() == 1);
	BuildRequest bodyReq;
	bodyReq.setName = plan.foreignBodyChecks[0].setName;
	bodyReq.sourceOspFile = scene.catalog.FindSetByName(bodyReq.setName)->sourceFile;
	bodyReq.projectPath = PathUtil::PathToUtf8(scene.scfg.projectPath);
	bodyReq.presets = &scene.catalog.Presets();
	const auto& ownBody = plan.foreignBodyChecks[0].looseBodyNifPath;
	REQUIRE_FALSE(Writer::CheckInstalledBodyMismatch(ownBody, bodyReq).mismatchDetected);
	bodyReq.presetName = "Curvy";
	REQUIRE(Writer::CheckInstalledBodyMismatch(ownBody, bodyReq).mismatchDetected);
	scene.SetPreset("Slim");
	REQUIRE(scene.Plan().foreignBodyChecks[0].presetName == "Slim");

	scene.pcfg.alwaysBuildGlobs = { kBody };
	REQUIRE(scene.Plan().units.size() == 5);
}

TEST_CASE("Originals are backed up when AutoSlide writes to Data itself", "[writer][backup]")
{
	Scene scene(false);
	const std::string cuirass0 = ReadBytes(scene.dataDir / (kCuirass + "_0.nif"));
	const std::string coat1 = ReadBytes(scene.dataDir / (kCoat + "_1.nif"));

	REQUIRE(scene.Play().size() == 5);
	REQUIRE(Writer::ReadAutoSlideMarker(scene.dataDir / (kCuirass + "_0.nif")).ownership == FileOwnership::Owned);
	REQUIRE(ReadBytes(scene.scfg.backupDir / (kCuirass + "_0.nif")) == cuirass0);
	REQUIRE(ReadBytes(scene.scfg.backupDir / (kCoat + "_1.nif")) == coat1);
	REQUIRE_FALSE(std::filesystem::exists(scene.scfg.backupDir / (kNewWig + "_1.nif")));

	// Rebuilding replaces our own files; the backup keeps the player's
	scene.SetPreset("Curvy");
	REQUIRE(scene.Play().size() == 5);
	REQUIRE(ReadBytes(scene.scfg.backupDir / (kCuirass + "_0.nif")) == cuirass0);
	REQUIRE(ReadBytes(scene.scfg.backupDir / (kCoat + "_1.nif")) == coat1);
}

TEST_CASE("Changing sPreset reshapes armor from its original mesh", "[autoconform][preset]")
{
	for (const bool separateOutput : { false, true }) {
		Scene scene(separateOutput);
		for (const auto& [preset, expectedY] : { std::pair{ "Curvy", 1.0f }, { "Slim", 0.5f }, { "", 0.0f }, { "Curvy", 1.0f } }) {
			scene.SetPreset(preset);
			const auto outcomes = scene.Play();
			REQUIRE(outcomes.contains(kCoat));
			for (const auto& stem : { kCoat, kCuirass }) {
				INFO(preset << " " << stem);
				REQUIRE(FirstVertexY(scene.OutDir() / (stem + "_0.nif")) == Approx(expectedY).margin(1e-3));
				REQUIRE(FirstVertexY(scene.OutDir() / (stem + "_1.nif")) == Approx(expectedY).margin(1e-3));
			}
			if (separateOutput) {
				// On the next launch MO2 shows the output mod's files in Data\.
				for (const auto* suffix : { "_0.nif", "_1.nif", ".tri" }) {
					std::filesystem::copy_file(
						scene.outputDir / (kCoat + suffix),
						scene.dataDir / (kCoat + suffix),
						std::filesystem::copy_options::overwrite_existing);
				}
			}
		}
	}
}

TEST_CASE("sNeverBuild leaves out outfits, groups and folders, but never the body", "[planner][catalog][exclude]")
{
	Scene scene(true);
	const auto bsDir = scene.dataDir / "CalienteTools" / "BodySlide";
	REQUIRE(WriteTextFile(bsDir / "SliderSets" / "CuirassUBE.osp",
		MakeOsp("Cuirass UBE", "Cuirass.nif", "meshes\\armor\\test", "cuirass", "CuirassShape", "Cuirass.osd", "Breasts", "CuirassBreasts")));
	REQUIRE(WriteTextFile(bsDir / "SliderGroups" / "ube.xml",
		R"(<SliderGroups><Group name="UBE 2.0 Outfits"><Member name="Cuirass UBE"/></Group></SliderGroups>)"));
	REQUIRE(scene.catalog.Scan(ProjectLocator::Locate(scene.dataDir, "")));

	const auto plan = [&](const std::vector<std::string>& names, const std::vector<std::string>& paths) {
		scene.catalog.ResolveConflicts({}, PathUtil::PathToUtf8(scene.dataDir), {}, names);
		scene.pcfg.femaleRefSliders = &scene.catalog.FindWinnerByStem(kBody)->sliderNames;
		scene.pcfg.neverBuildGlobs = paths;
		return scene.Plan();
	};
	const auto builds = [](const PlanResult& result, const std::string& stem) {
		return std::ranges::any_of(result.units, [&](const PlannedUnit& u) { return u.outputStem == stem; });
	};

	// Another version of the outfit takes over, by group or by outfit name
	plan({ "ube*" }, {});
	REQUIRE(scene.catalog.FindWinnerByStem(kCuirass)->name == "Cuirass");
	plan({ "Cuirass" }, {});
	REQUIRE(scene.catalog.FindWinnerByStem(kCuirass)->name == "Cuirass UBE");

	// No version left: neither built nor conformed instead
	auto result = plan({ "Cuirass*" }, {});
	REQUIRE(scene.catalog.IsExcluded(kCuirass));
	REQUIRE_FALSE(builds(result, kCuirass));
	REQUIRE(std::ranges::count(result.skipped, SkipReason::Excluded, &SkippedUnit::reason) == 1);
	REQUIRE(builds(result, kCoat));

	// Folders, also for armor without BodySlide files
	result = plan({}, { "meshes\\armor\\nonosp\\*" });
	REQUIRE_FALSE(builds(result, kCoat));
	REQUIRE(builds(result, kCuirass));
	result = plan({}, { "meshes/armor/*" });
	REQUIRE_FALSE(builds(result, kCoat));
	REQUIRE_FALSE(builds(result, kCuirass));

	// Body, hands and feet are never left out
	result = plan({ "Body*" }, { "meshes\\actors\\*" });
	REQUIRE(builds(result, kBody));
	REQUIRE(builds(result, kCoat));

	// Nothing left out without the setting
	result = plan({}, {});
	REQUIRE(result.units.size() == 5);
	REQUIRE_FALSE(scene.catalog.IsExcluded(kCuirass));
}
