// SPDX-License-Identifier: GPL-3.0-or-later
#include <catch2/catch.hpp>

#include "SyntheticFixtures.h"
#include "bodyslide/BuildPipeline.h"
#include "core/ArmaStemMeta.h"
#include "core/BsaIndex.h"
#include "core/Catalog.h"
#include "core/InstalledBody.h"
#include "core/Manifest.h"
#include "core/PathUtil.h"
#include "core/Planner.h"
#include "core/ProjectLocator.h"
#include "core/Writer.h"

#include <chrono>
#include <filesystem>
#include <format>
#include <fstream>
#include <string>
#include <unordered_map>
#include <vector>

using namespace AutoSlide;
using namespace AutoSlide::TestFixtures;

namespace
{
	const std::vector<nifly::Triangle> kTris = { { 0, 1, 2 }, { 0, 2, 3 } };

	std::vector<nifly::Vector3> QuadAt(float y)
	{
		return { { 0.0f, y, 0.0f }, { 1.0f, y, 0.0f }, { 1.0f, y + 1.0f, 0.0f }, { 0.0f, y + 1.0f, 0.0f } };
	}

	// A body mod with three variants of one body: plain, with physics bones, and with underwear.
	// The Breasts slider moves each vertex by +1 on Y.
	struct BodyMod
	{
		TempDir tmp{ "bodymod" };
		std::filesystem::path dataDir = tmp.path / "Data";
		std::filesystem::path bsDir = dataDir / "CalienteTools" / "BodySlide";
		Catalog catalog;
		Manifest manifest;

		BodyMod()
		{
			const auto shapeDir = bsDir / "ShapeData" / "Test";
			REQUIRE(WriteSkinnedArmorNif(shapeDir / "plain.nif", "BodyShape", QuadAt(0.0f), kTris, { "NPC Spine2 [Spn2]" }));
			REQUIRE(WriteSkinnedArmorNif(shapeDir / "physics.nif", "BodyShape", QuadAt(0.0f), kTris, { "NPC Spine2 [Spn2]", "NPC L Breast" }));
			REQUIRE(WriteTestNif(shapeDir / "underwear.nif", { "BodyShape", "Bra" }));
			const nifly::Vector3 up{ 0.0f, 1.0f, 0.0f };
			REQUIRE(WriteTestOsd(shapeDir / "body.osd", { { "Breasts", { { 0, up }, { 1, up }, { 2, up }, { 3, up } } } }));
			for (const std::string name : { "plain", "physics", "underwear" }) {
				REQUIRE(WriteTextFile(bsDir / "SliderSets" / (name + ".osp"),
					MakeOsp("Body " + name, name + ".nif", "meshes\\actors\\character\\character assets", "femalebody", "BodyShape", "body.osd", "Breasts", "Breasts")));
			}
			REQUIRE(WriteTextFile(bsDir / "SliderPresets" / "presets.xml", R"(<SliderPresets>
  <Preset name="Curvy" set="Body plain"><SetSlider name="Breasts" size="big" value="100"/><SetSlider name="Breasts" size="small" value="60"/></Preset>
  <Preset name="Curvy, thin arms" set="Body plain"><SetSlider name="Breasts" size="big" value="100"/><SetSlider name="Breasts" size="small" value="10"/></Preset>
  <Preset name="Slim" set="Body plain"><SetSlider name="Breasts" size="big" value="50"/><SetSlider name="Breasts" size="small" value="50"/></Preset>
</SliderPresets>)"));
			REQUIRE(catalog.Scan(ProjectLocator::Locate(dataDir)));
		}

		InstalledBody Inspect(bool findPreset = true) const
		{
			return InspectInstalledBody(catalog, manifest, dataDir, bsDir, kFemaleBodyStem, findPreset);
		}

		// Puts a body in Data\, built the way BodySlide or a mod author would.
		void Install(const std::string& setName, const std::string& preset, const std::string& marker = {})
		{
			BuildRequest req;
			req.setName = setName;
			req.sourceOspFile = catalog.FindSetByName(setName)->sourceFile;
			req.projectPath = PathUtil::PathToUtf8(bsDir);
			req.presets = &catalog.Presets();
			req.presetName = preset;
			req.fingerprint = marker;
			auto built = BuildPipeline::BuildInMemory(req);
			REQUIRE(built.status == BuildInMemoryResult::Status::Ok);
			const auto stem = dataDir / kFemaleBodyStem;
			std::filesystem::create_directories(stem.parent_path());
			std::ofstream small(stem.native() + L"_0.nif", std::ios::binary);
			std::ofstream big(stem.native() + L"_1.nif", std::ios::binary);
			REQUIRE(built.nifSmall.Save(small) == 0);
			REQUIRE(built.nifBig.Save(big) == 0);
		}
	};
}

TEST_CASE("The installed body is traced back to its BodySlide set and preset", "[installedbody]")
{
	BodyMod mod;
	REQUIRE(mod.Inspect().setNames.empty());
	REQUIRE_FALSE(mod.Inspect().preset);

	SECTION("each variant and preset")
	{
		for (const std::string set : { "Body plain", "Body physics", "Body underwear" }) {
			for (const std::string preset : { "Curvy", "Curvy, thin arms", "Slim", "" }) {
				INFO(set << " / " << preset);
				mod.Install(set, preset);
				const auto body = mod.Inspect();
				REQUIRE(body.setNames == std::vector{ set });
				REQUIRE(body.preset == preset);
				REQUIRE_FALSE(body.builtByAutoSlide);
			}
		}
	}

	SECTION("without looking for a preset, only the neutral shape is noticed")
	{
		mod.Install("Body underwear", "Curvy");
		REQUIRE(mod.Inspect(false).setNames == std::vector<std::string>{ "Body underwear" });
		REQUIRE_FALSE(mod.Inspect(false).preset);
		mod.Install("Body underwear", "");
		REQUIRE(mod.Inspect(false).preset == "");
	}

	SECTION("bodies that are a little off, or made by hand")
	{
		const auto install = [&](float small, float big, const std::string& shape) {
			const auto stem = kFemaleBodyStem;
			REQUIRE(WriteSkinnedArmorNif(mod.dataDir / (stem + "_0.nif"), shape, QuadAt(small), kTris, { "NPC Spine2 [Spn2]" }));
			REQUIRE(WriteSkinnedArmorNif(mod.dataDir / (stem + "_1.nif"), shape, QuadAt(big), kTris, { "NPC Spine2 [Spn2]" }));
			return mod.Inspect();
		};
		REQUIRE(install(0.63f, 1.03f, "BodyShape").preset == "Curvy");
		REQUIRE(install(0.5f, 0.48f, "BodyShape").preset == "Slim");

		const auto custom = install(0.8f, 1.2f, "BodyShape");
		REQUIRE(custom.setNames == std::vector<std::string>{ "Body plain" });
		REQUIRE_FALSE(custom.preset);

		REQUIRE(install(0.0f, 0.0f, "OtherBody").setNames.empty());
	}

	SECTION("the manifest is trusted until the files change")
	{
		mod.Install("Body plain", "Curvy", "0123456789abcdef");
		const auto relNifs = Writer::NifRelPaths(kFemaleBodyStem, OutputNifLayout::GenWeights);
		ManifestEntry entry;
		entry.setName = "Body underwear";
		entry.preset = "Slim";
		for (const auto& rel : relNifs) {
			entry.fileStamps.push_back(Writer::StampFile(mod.dataDir, rel));
		}
		mod.manifest.Upsert(kFemaleBodyStem, entry);
		REQUIRE(mod.Inspect().builtByAutoSlide);
		REQUIRE(mod.Inspect().setNames == std::vector<std::string>{ "Body underwear" });
		REQUIRE(mod.Inspect().preset == "Slim");

		const auto nif = mod.dataDir / relNifs.back();
		std::filesystem::last_write_time(nif, std::filesystem::last_write_time(nif) + std::chrono::seconds(1));
		REQUIRE(mod.Inspect().setNames == std::vector<std::string>{ "Body plain" });
		REQUIRE(mod.Inspect().preset == "Curvy");
	}
}

TEST_CASE("BodySlide's record only beats a body that AutoSlide built earlier", "[installedbody][preset]")
{
	BodyMod mod;
	const auto now = std::filesystem::file_time_type::clock::now();
	const auto choose = [&](bool builtByAutoSlide, std::chrono::hours age) {
		InstalledBody body;
		body.preset = "Slim";
		body.builtByAutoSlide = builtByAutoSlide;
		body.time = now - age;
		return mod.catalog.ChoosePresetOfBody(kFemaleBodyStem, "", body).name;
	};
	REQUIRE(choose(true, std::chrono::hours(1)) == "Slim");

	const std::string dayAgo = std::format("{:%FT%T}+00:00", std::chrono::floor<std::chrono::seconds>(std::chrono::system_clock::now() - std::chrono::hours(24)));
	for (const bool hasBuildRecord : { true, false }) {
		INFO(hasBuildRecord);
		if (hasBuildRecord) {
			REQUIRE(WriteTextFile(mod.bsDir / "BuildSelection.xml",
				R"(<BuildSelection><Built path="meshes\actors\character\character assets\femalebody" folder="C:\Data\" set="Body plain" preset="Curvy" time=")" + dayAgo + R"("/></BuildSelection>)"));
		} else {
			std::filesystem::remove(mod.bsDir / "BuildSelection.xml");
			REQUIRE(WriteTextFile(mod.bsDir / "BodySlide.xml", "<BodySlideConfig><SelectedPreset>Curvy</SelectedPreset></BodySlideConfig>"));
			std::filesystem::last_write_time(mod.bsDir / "BodySlide.xml", now - std::chrono::hours(24));
		}
		REQUIRE(mod.catalog.Scan(ProjectLocator::Locate(mod.dataDir)));

		REQUIRE(choose(true, std::chrono::hours(1)) == "Slim");    // AutoSlide's body is newer
		REQUIRE(choose(true, std::chrono::hours(48)) == "Curvy");  // BodySlide was used since
		REQUIRE(choose(false, std::chrono::hours(48)) == "Slim");  // the player's own body is what counts
		REQUIRE(mod.catalog.ChoosePresetOfBody(kFemaleBodyStem, "", {}).name == "Curvy");
	}
}

TEST_CASE("An old BodySlide choice does not replace the installed body", "[installedbody][catalog]")
{
	BodyMod mod;
	const auto now = std::filesystem::file_time_type::clock::now();
	const auto selectionXml = mod.bsDir / "BuildSelection.xml";
	const std::string choice = R"(<OutputChoice path="meshes\actors\character\character assets\femalebody" choice="Body physics"/>)";
	const auto record = [](const std::string& time) {
		return R"(<Built path="meshes\actors\character\character assets\femalebody" folder="C:\Data\" set="Body underwear" preset="Slim" time=")" + time + R"("/>)";
	};
	const auto scan = [&](const std::string& xml) {
		REQUIRE(WriteTextFile(selectionXml, "<BuildSelection>" + xml + "</BuildSelection>"));
		std::filesystem::last_write_time(selectionXml, now - std::chrono::hours(24));
		REQUIRE(mod.catalog.Scan(ProjectLocator::Locate(mod.dataDir)));
	};
	const auto winner = [&](const std::string& installedSet, bool builtByAutoSlide, std::chrono::hours age) {
		InstalledBody body;
		if (!installedSet.empty()) {
			body.setNames = { installedSet };
		}
		body.builtByAutoSlide = builtByAutoSlide;
		body.time = now - age;
		mod.catalog.ResolveConflicts({}, "", { { kFemaleBodyStem, body } });
		return mod.catalog.FindWinnerByStem(kFemaleBodyStem)->name;
	};
	const std::chrono::hours recent(1);
	const std::chrono::hours old(48);

	scan(choice);
	REQUIRE(winner("", false, recent) == "Body physics");            // no body to go by
	REQUIRE(winner("Body physics", false, recent) == "Body physics");
	REQUIRE(winner("Body plain", false, old) == "Body plain");       // the player's own body
	REQUIRE(winner("Body plain", true, recent) == "Body plain");     // built by AutoSlide after the choice
	REQUIRE(winner("Body plain", true, old) == "Body physics");      // chosen since

	// A dated build of the body says more than the choice, whatever else BodySlide built later
	scan(choice + record("2020-01-01T12:00:00+01:00"));
	REQUIRE(winner("Body plain", true, old) == "Body plain");
	REQUIRE(winner("Body underwear", true, old) == "Body underwear");
	scan(choice + record("2999-01-01T12:00:00+01:00"));
	REQUIRE(winner("Body plain", true, recent) == "Body underwear");
	REQUIRE(winner("Body plain", false, recent) == "Body plain");
}

TEST_CASE("Armor for men uses the male body's preset", "[planner][preset]")
{
	BodyMod mod;
	REQUIRE(WriteTextFile(mod.bsDir / "SliderSets" / "armor.osp",
		MakeOsp("Robe", "plain.nif", "meshes\\armor", "robe", "BodyShape", "body.osd", "Breasts", "Breasts")));
	REQUIRE(WriteTextFile(mod.bsDir / "SliderSets" / "armor_m.osp",
		MakeOsp("Robe M", "plain.nif", "meshes\\armor", "robe_m", "BodyShape", "body.osd", "Breasts", "Breasts")));
	REQUIRE(mod.catalog.Scan(ProjectLocator::Locate(mod.dataDir)));
	mod.catalog.ResolveConflicts({}, "");

	PlannerConfig config;
	config.dataDir = mod.dataDir;
	config.projectPath = mod.bsDir;
	config.presetName = "Curvy";
	config.malePresetName = "Slim";
	const std::unordered_map<std::string, ArmaStemMeta> meta = {
		{ "meshes\\armor\\robe", ArmaStemMeta{ true, true, false, false, true, 1u << 2 } },
		{ "meshes\\armor\\robe_m", ArmaStemMeta{ false, true, false, false, true, 1u << 2 } }
	};
	const auto plan = Planner::Plan(mod.catalog, BsaIndex{}, Manifest{}, config, { "meshes\\armor\\robe", "meshes\\armor\\robe_m" }, {}, &meta);
	REQUIRE(plan.units.size() == 2);
	REQUIRE(plan.units[0].presetName == "Curvy");  // worn by both
	REQUIRE(plan.units[1].presetName == "Slim");
}
