// SPDX-License-Identifier: GPL-3.0-or-later
// Problems that players reported, reduced to the smallest load order that shows them.
#include <catch2/catch.hpp>

#include "SyntheticFixtures.h"
#include "core/ArmaStemMeta.h"
#include "core/BsaIndex.h"
#include "core/Catalog.h"
#include "core/Fingerprint.h"
#include "core/Manifest.h"
#include "core/PathUtil.h"
#include "core/Planner.h"
#include "core/ProjectLocator.h"
#include "core/Scheduler.h"

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

using namespace AutoSlide;
using namespace AutoSlide::TestFixtures;

namespace
{
	const std::vector<nifly::Vector3> kVerts = { { 0.0f, 0.0f, 0.0f }, { 1.0f, 0.0f, 0.0f }, { 1.0f, 1.0f, 0.0f }, { 0.0f, 1.0f, 0.0f } };
	const std::vector<nifly::Triangle> kTris = { { 0, 1, 2 }, { 0, 2, 3 } };
	const std::vector<std::string> kBones = { "NPC Spine2 [Spn2]" };

	struct TestSlider
	{
		std::string name;
		int small = 0;
		int big = 0;
		bool hidden = false;
	};

	// How far each slider moves a vertex on Y at 100%, so that the sum tells which ones were applied.
	const std::unordered_map<std::string, float> kMoves = {
		{ "TorsoMass", 1.0f }, { "LegsSize", 10.0f }, { "Weight 0 to 1", 100.0f }, { "Breasts", 1.0f }, { "Butt", 10.0f }
	};

	struct LoadOrder
	{
		TempDir tmp{ "reports" };
		std::filesystem::path dataDir = tmp.path / "Data";
		std::filesystem::path bsDir = dataDir / "CalienteTools" / "BodySlide";
		Catalog catalog;
		BsaIndex bsaIndex;
		Manifest manifest;
		PlannerConfig pcfg;
		SchedulerConfig scfg;
		std::unordered_set<std::string> referenced;
		std::unordered_map<std::string, ArmaStemMeta> stemMeta;

		LoadOrder()
		{
			std::unordered_map<std::string, std::unordered_map<std::uint16_t, nifly::Vector3>> diffs;
			for (const auto& [name, y] : kMoves) {
				for (std::uint16_t i = 0; i < 4; ++i) {
					diffs[name][i] = { 0.0f, y, 0.0f };
				}
			}
			REQUIRE(WriteTestOsd(bsDir / "ShapeData" / "Test" / "all.osd", diffs));
		}

		void AddSet(const std::string& name, const std::string& stem, const std::vector<TestSlider>& sliders)
		{
			REQUIRE(WriteSkinnedArmorNif(bsDir / "ShapeData" / "Test" / (name + ".nif"), "Shape", kVerts, kTris, kBones));
			const auto slash = stem.find_last_of('\\');
			std::string osp =
				"<SliderSetInfo version=\"1\">\n"
				"  <SliderSet name=\"" + name + "\">\n"
				"    <DataFolder>Test</DataFolder>\n"
				"    <SourceFile>" + name + ".nif</SourceFile>\n"
				"    <OutputPath>" + stem.substr(0, slash) + "</OutputPath>\n"
				"    <OutputFile GenWeights=\"true\">" + stem.substr(slash + 1) + "</OutputFile>\n"
				"    <Shape target=\"Shape\">Shape</Shape>\n";
			for (const auto& s : sliders) {
				osp += "    <Slider name=\"" + s.name + "\" invert=\"false\" small=\"" + std::to_string(s.small) + "\" big=\"" +
				       std::to_string(s.big) + "\"" + (s.hidden ? " hidden=\"true\"" : "") + ">\n"
				       "      <Data name=\"" + s.name + "\" target=\"Shape\" local=\"true\">all.osd\\" + s.name + "</Data>\n"
				       "    </Slider>\n";
			}
			REQUIRE(WriteTextFile(bsDir / "SliderSets" / (name + ".osp"), osp + "  </SliderSet>\n</SliderSetInfo>\n"));
			AddWorn(stem, stem.ends_with("_m") || stem == kMaleBodyStem);
		}

		void AddWorn(const std::string& stem, bool male)
		{
			referenced.insert(stem);
			stemMeta[stem] = ArmaStemMeta{ !male, male, false, false, true, 1u << 2 };
		}

		void Scan()
		{
			const auto loc = ProjectLocator::Locate(dataDir, "");
			REQUIRE(loc.found);
			REQUIRE(catalog.Scan(loc));
			catalog.ResolveConflicts({}, PathUtil::PathToUtf8(dataDir));
			pcfg.dataDir = scfg.dataDir = dataDir;
			pcfg.outputDir = scfg.outputDir = tmp.path / "AutoSlide Output";
			pcfg.projectPath = scfg.projectPath = loc.projectPath;
			scfg.presets = &catalog.Presets();
			scfg.buildSelection = &catalog.GetBuildSelection();
			pcfg.femaleBody = scfg.femaleRefBody = catalog.FindWinnerByStem(kFemaleBodyStem);
			pcfg.maleBody = scfg.maleRefBody = catalog.FindWinnerByStem(kMaleBodyStem);
			if (pcfg.femaleBody) {
				pcfg.femaleRefSetName = pcfg.femaleBody->name;
				pcfg.femaleRefFp = Fingerprint::ComputeReferenceBodyFingerprint(*pcfg.femaleBody, loc.projectPath);
				pcfg.femaleRefSliders = &pcfg.femaleBody->sliderNames;
			}
		}

		PlanResult Plan() const { return Planner::Plan(catalog, bsaIndex, manifest, pcfg, referenced, {}, &stemMeta); }

		// One game session: plan, build, and record the results like the plugin does.
		std::unordered_map<std::string, UnitOutcome> Play()
		{
			std::mutex mutex;
			std::unordered_map<std::string, UnitOutcome> outcomes;
			Scheduler sched;
			sched.Start(scfg, Plan().units, [&](const UnitOutcome& out) {
				std::lock_guard<std::mutex> lock(mutex);
				if (out.success) {
					manifest.Upsert(out.outputStem, ManifestEntry{
						out.setName, "", out.fingerprint, out.presetName, out.committedRelPaths, "", out.committedFileStamps, out.keptInstalled });
				} else if (out.wouldFailAgain) {
					manifest.SetFailure(out.outputStem, ManifestFailure{ out.attempt, out.errorMessage });
				}
				outcomes.emplace(out.outputStem, out);
			});
			REQUIRE(sched.WaitSlice(std::chrono::seconds(30)));
			sched.Join();
			return outcomes;
		}

		float BuiltY(const std::string& relNif) const
		{
			nifly::NifFile nif;
			std::ifstream in(scfg.outputDir / relNif, std::ios::binary);
			REQUIRE(nif.Load(in) == 0);
			std::vector<nifly::Vector3> verts;
			REQUIRE(nif.GetVertsForShape(nif.GetShapes().at(0), verts));
			return verts.at(0).y;
		}
	};

	std::size_t CountFailedBefore(const std::vector<SkippedUnit>& skipped)
	{
		return static_cast<std::size_t>(std::ranges::count(skipped, SkipReason::FailedBefore, &SkippedUnit::reason));
	}
}

TEST_CASE("HIMBO armor whose sliders start at another value than the body's is built in the body's shape", "[planner][reports]")
{
	const std::string oldRefit = "meshes\\armor\\old\\cuirass_m";
	const std::string newRefit = "meshes\\armor\\new\\cuirass_m";
	const std::string robe = "meshes\\armor\\robe\\robe";
	const TestSlider weight{ "Weight 0 to 1", 0, 100, true };

	LoadOrder game;
	game.AddSet("Female Body", kFemaleBodyStem, { { "Breasts" }, { "Butt" } });
	game.AddSet("Male Body", kMaleBodyStem, { { "TorsoMass" }, { "LegsSize" }, weight });
	// The defaults of an older HIMBO, which many refits still have
	game.AddSet("Old Refit", oldRefit, { { "TorsoMass", 0, 100 }, { "LegsSize", 100, 100 }, weight });
	game.AddSet("New Refit", newRefit, { { "TorsoMass" }, { "LegsSize" }, weight });
	// Armor for women keeps its own defaults, even with a slider that the male body has as well
	game.AddSet("Robe", robe, { { "Breasts", 0, 100 }, { "Butt" }, { "TorsoMass", 0, 100 } });
	REQUIRE(WriteTextFile(game.bsDir / "SliderPresets" / "presets.xml",
		R"(<SliderPresets><Preset name="Half" set="Male Body"><SetSlider name="TorsoMass" size="big" value="50"/></Preset></SliderPresets>)"));
	game.Scan();

	SECTION("neutral shape")
	{
		for (const auto& [stem, out] : game.Play()) {
			INFO(stem << ": " << out.errorMessage);
			REQUIRE(out.success);
		}
		for (const auto& stem : { kMaleBodyStem, oldRefit, newRefit }) {
			INFO(stem);
			CHECK(game.BuiltY(stem + "_0.nif") == Approx(0.0f).margin(0.001));
			CHECK(game.BuiltY(stem + "_1.nif") == Approx(100.0f));  // the hidden weight slider is still applied
		}
		CHECK(game.BuiltY(robe + "_1.nif") == Approx(2.0f));
		REQUIRE(game.Plan().units.empty());
	}

	SECTION("sliders that a preset leaves out")
	{
		game.pcfg.malePresetName = "Half";
		game.Play();
		for (const auto& stem : { kMaleBodyStem, oldRefit, newRefit }) {
			INFO(stem);
			CHECK(game.BuiltY(stem + "_0.nif") == Approx(0.0f).margin(0.001));
			CHECK(game.BuiltY(stem + "_1.nif") == Approx(100.5f));
		}
	}

	SECTION("only the armor that comes out different is built again after the update")
	{
		for (const auto& unit : game.Plan().units) {
			const auto before = Fingerprint::ComputeUnitFingerprint(
				*unit.setEntry, game.pcfg.projectPath, "", &game.catalog.Presets(), &game.catalog.GetBuildSelection(), true);
			INFO(unit.outputStem);
			CHECK((unit.fingerprint == before) == (unit.outputStem != oldRefit));
		}
	}
}

TEST_CASE("Armor for men follows a body whose own sliders do not start at zero", "[planner][reports]")
{
	const std::string zeroed = "meshes\\armor\\zeroed\\cuirass_m";
	const std::string partial = "meshes\\armor\\partial\\cuirass_m";
	LoadOrder game;
	game.AddSet("Female Body", kFemaleBodyStem, { { "Breasts" }, { "Butt" } });
	game.AddSet("Male Body", kMaleBodyStem, { { "TorsoMass", 0, 100 }, { "LegsSize", 0, 50 } });
	game.AddSet("Zeroed", zeroed, { { "TorsoMass" }, { "LegsSize" } });
	game.AddSet("Partial", partial, { { "TorsoMass", 0, 100 } });  // does not reach the legs
	game.Scan();
	for (const auto& [stem, out] : game.Play()) {
		INFO(stem << ": " << out.errorMessage);
		REQUIRE(out.success);
	}
	CHECK(game.BuiltY(kMaleBodyStem + "_1.nif") == Approx(6.0f));
	CHECK(game.BuiltY(zeroed + "_0.nif") == Approx(0.0f).margin(0.001));
	CHECK(game.BuiltY(zeroed + "_1.nif") == Approx(6.0f));
	CHECK(game.BuiltY(partial + "_1.nif") == Approx(1.0f));
	REQUIRE(game.Plan().units.empty());
}

TEST_CASE("Without a male body, armor for men keeps its own slider values", "[planner][reports]")
{
	const std::string refit = "meshes\\armor\\old\\cuirass_m";
	LoadOrder game;
	game.AddSet("Female Body", kFemaleBodyStem, { { "Breasts" } });
	game.AddSet("Old Refit", refit, { { "TorsoMass", 0, 100 } });
	game.Scan();
	REQUIRE(game.pcfg.maleBody == nullptr);
	REQUIRE(game.Play().at(refit).success);
	CHECK(game.BuiltY(refit + "_1.nif") == Approx(1.0f));
}

TEST_CASE("A mesh that cannot be built is not tried again on every launch", "[planner][scheduler][reports]")
{
	const std::string cuirass = "meshes\\armor\\test\\cuirass";
	const std::string coat = "meshes\\armor\\nonosp\\coat";
	const std::string ring = "meshes\\armor\\nonosp\\ring";

	LoadOrder game;
	game.AddSet("Female Body", kFemaleBodyStem, { { "Breasts" } });
	game.AddSet("Cuirass", cuirass, { { "Breasts" } });
	const auto cuirassNif = game.bsDir / "ShapeData" / "Test" / "Cuirass.nif";
	std::filesystem::remove(cuirassNif);
	// Its two weights do not belong together
	game.AddWorn(coat, false);
	REQUIRE(WriteSkinnedArmorNif(game.dataDir / (coat + "_0.nif"), "Coat_0", kVerts, kTris, kBones));
	REQUIRE(WriteSkinnedArmorNif(game.dataDir / (coat + "_1.nif"), "Coat_1", kVerts, kTris, kBones));
	// Nothing on it follows the body
	game.AddWorn(ring, false);
	REQUIRE(WriteSkinnedArmorNif(game.dataDir / (ring + ".nif"), "Ring", kVerts, kTris, { "NPC Head [Head]" }));
	game.Scan();

	const auto first = game.Play();
	REQUIRE(first.size() == 4);
	REQUIRE(first.at(kFemaleBodyStem).success);
	REQUIRE(first.at(ring).skipped);
	for (const auto& stem : { cuirass, coat, ring }) {
		INFO(stem);
		REQUIRE_FALSE(first.at(stem).success);
		REQUIRE(first.at(stem).wouldFailAgain);
	}

	// The next launch reads the manifest from disk
	const auto path = game.tmp.path / "manifest.json";
	REQUIRE(game.manifest.SaveAtomic(path));
	REQUIRE(game.manifest.Load(path));
	auto plan = game.Plan();
	REQUIRE(plan.units.empty());
	REQUIRE(CountFailedBefore(plan.skipped) == 3);

	SECTION("until its files change")
	{
		REQUIRE(WriteSkinnedArmorNif(game.dataDir / (coat + "_0.nif"), "Coat_1", kVerts, kTris, kBones));
		plan = game.Plan();
		REQUIRE(plan.units.size() == 1);
		REQUIRE(plan.units[0].outputStem == coat);

		REQUIRE(WriteSkinnedArmorNif(cuirassNif, "Shape", kVerts, kTris, kBones));
		const auto second = game.Play();
		REQUIRE(second.size() == 2);
		REQUIRE(second.at(coat).success);
		REQUIRE(second.at(cuirass).success);
		REQUIRE(game.manifest.FindFailure(coat) == nullptr);
		REQUIRE(game.Plan().units.empty());
	}

	SECTION("or the settings that decide about it do")
	{
		game.pcfg.conformOptions.proximityRadius += 1.0f;
		plan = game.Plan();
		REQUIRE(plan.units.size() == 2);  // coat and ring
	}
}

TEST_CASE("A build that failed for another reason than the mesh is tried again", "[scheduler][reports]")
{
	const std::string coat = "meshes\\armor\\nonosp\\coat";
	LoadOrder game;
	game.AddSet("Female Body", kFemaleBodyStem, { { "Breasts" } });
	game.AddWorn(coat, false);
	REQUIRE(WriteSkinnedArmorNif(game.dataDir / (coat + ".nif"), "Coat", kVerts, kTris, kBones));
	game.Scan();
	game.scfg.femaleRefBody = nullptr;  // the body could not be read this time

	const auto outcomes = game.Play();
	REQUIRE_FALSE(outcomes.at(coat).success);
	REQUIRE_FALSE(outcomes.at(coat).wouldFailAgain);
	REQUIRE(game.Plan().units.size() == 1);
}

TEST_CASE("Armor in a BSA archive that cannot be conformed is only read again if the archive changes", "[planner][bsa][reports]")
{
	const std::string coat = "meshes\\armor\\nonosp\\coat";
	const std::vector<std::byte> bytes(8, std::byte{ 1 });
	LoadOrder game;
	game.AddSet("Female Body", kFemaleBodyStem, { { "Breasts" } });
	game.AddWorn(coat, false);
	REQUIRE(WriteTestBsa(game.dataDir / "Coat.bsa", { { coat + "_0.nif", bytes }, { coat + "_1.nif", bytes } }));
	game.Scan();

	const auto pendingProbes = [&]() {
		game.bsaIndex.Build(game.dataDir);
		return Planner::PlanStage1(game.catalog, game.bsaIndex, game.manifest, game.pcfg, game.referenced, &game.stemMeta).pendingBsaProbes;
	};
	const auto first = pendingProbes();
	REQUIRE(first.size() == 1);
	game.manifest.SetFailure(coat, ManifestFailure{ first[0].candidate.attempt, "Vertex count mismatch" });
	REQUIRE(pendingProbes().empty());

	REQUIRE(WriteTestBsa(game.dataDir / "Other.bsa", { { "meshes\\armor\\other.nif", bytes } }));
	REQUIRE(pendingProbes().empty());

	REQUIRE(WriteTestBsa(game.dataDir / "Coat.bsa", { { coat + "_0.nif", bytes }, { coat + "_1.nif", std::vector<std::byte>(64, std::byte{ 2 }) } }));
	REQUIRE(pendingProbes().size() == 1);
}
