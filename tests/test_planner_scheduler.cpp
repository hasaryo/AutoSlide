// SPDX-License-Identifier: GPL-3.0-or-later
#include <catch2/catch.hpp>

#include "SyntheticFixtures.h"
#include "core/BsaIndex.h"
#include "core/Catalog.h"
#include "core/Manifest.h"
#include "core/PathUtil.h"
#include "core/Planner.h"
#include "core/ProjectLocator.h"
#include "core/Scheduler.h"

using namespace AutoSlide;
using namespace AutoSlide::TestFixtures;

TEST_CASE("Planner and Scheduler build referenced + sAlwaysBuild units and skip up-to-date/BSA-morphed", "[planner][scheduler]")
{
	TempDir root("plan_sched");
	const auto dataDir = root.path / "Data";
	const auto bsDir = dataDir / "CalienteTools" / "BodySlide";

	REQUIRE(WriteTestNif(bsDir / "ShapeData" / "Pack" / "ref.nif", { "Body" }, true));
	REQUIRE(WriteTestNif(bsDir / "ShapeData" / "Pack" / "unref.nif", { "Body" }, true));
	REQUIRE(WriteTestNif(bsDir / "ShapeData" / "Pack" / "dav.nif", { "Body" }, true));
	REQUIRE(WriteTestNif(bsDir / "ShapeData" / "Pack" / "bsa_morphed.nif", { "Body" }, true));

	WriteTextFile(bsDir / "SliderSets" / "pack.osp", R"(<?xml version="1.0" encoding="UTF-8"?>
<SliderSetInfo version="1">
  <SliderSet name="RefArmor">
    <DataFolder>Pack</DataFolder>
    <SourceFile>ref.nif</SourceFile>
    <OutputPath>meshes\armor\ref</OutputPath>
    <OutputFile GenWeights="true">Cuirass</OutputFile>
    <Shape target="Body">Body</Shape>
  </SliderSet>
  <SliderSet name="UnrefArmor">
    <DataFolder>Pack</DataFolder>
    <SourceFile>unref.nif</SourceFile>
    <OutputPath>meshes\armor\unref</OutputPath>
    <OutputFile GenWeights="false">Helm</OutputFile>
    <Shape target="Body">Body</Shape>
  </SliderSet>
  <SliderSet name="DavArmor">
    <DataFolder>Pack</DataFolder>
    <SourceFile>dav.nif</SourceFile>
    <OutputPath>meshes\armor\dav</OutputPath>
    <OutputFile GenWeights="true">Variant</OutputFile>
    <Shape target="Body">Body</Shape>
  </SliderSet>
  <SliderSet name="BsaMorphedArmor">
    <DataFolder>Pack</DataFolder>
    <SourceFile>bsa_morphed.nif</SourceFile>
    <OutputPath>meshes\armor\bsam</OutputPath>
    <OutputFile GenWeights="true">BsaM</OutputFile>
    <Shape target="Body">Body</Shape>
  </SliderSet>
</SliderSetInfo>)");

	std::vector<std::byte> dummy{ std::byte{ 1 } };
	REQUIRE(WriteTestBsa(dataDir / "Morphed.bsa", {
		{ "meshes\\armor\\bsam\\bsam_0.nif", dummy },
		{ "meshes\\armor\\bsam\\bsam_1.nif", dummy }
	}));

	auto loc = ProjectLocator::Locate(dataDir);
	Catalog cat;
	REQUIRE(cat.Scan(loc));
	cat.ResolveConflicts({}, PathUtil::PathToUtf8(dataDir));

	BsaIndex bsa;
	bsa.Build(dataDir);
	Manifest mf;

	PlannerConfig cfg;
	cfg.dataDir = dataDir;
	cfg.projectPath = bsDir;
	cfg.buildTriMorphs = true;
	cfg.buildUnreferenced = false;
	cfg.alwaysBuildGlobs = { "meshes\\armor\\dav\\*" };

	std::unordered_set<std::string> referenced = {
		"meshes\\armor\\ref\\cuirass",
		"meshes\\armor\\bsam\\bsam"
	};

	auto probeFn = [](const std::string& relNif) -> ProbeResult {
		if (relNif == "meshes\\armor\\bsam\\bsam_0.nif") {
			return ProbeResult{ true, true, "armor\\bsam\\BsaM.tri", true };
		}
		return ProbeResult{ false, false, "", false };
	};

	auto plan = Planner::Plan(cat, bsa, mf, cfg, referenced, probeFn);
	REQUIRE(plan.units.size() == 2);  // RefArmor (prio 1) + DavArmor (prio 2)
	REQUIRE(plan.units[0].setEntry->name == "RefArmor");
	REQUIRE(plan.units[0].priority == 1);
	REQUIRE(plan.units[1].setEntry->name == "DavArmor");
	REQUIRE(plan.units[1].priority == 2);

	Scheduler sched;
	SchedulerConfig scfg;
	scfg.dataDir = dataDir;
	scfg.projectPath = bsDir;
	scfg.presets = &cat.Presets();
	scfg.buildSelection = &cat.GetBuildSelection();
	scfg.numThreads = 2;

	sched.Start(scfg, plan.units, [&](const UnitOutcome& out) {
		REQUIRE(out.success);
		mf.Upsert(out.outputStem, ManifestEntry{ out.setName, "", out.fingerprint, "", out.committedRelPaths, "" });
	});
	REQUIRE(sched.WaitSlice(std::chrono::seconds(10)));
	sched.Join();

	auto prog = sched.GetProgress();
	REQUIRE(prog.completed == 2);
	REQUIRE(prog.succeeded == 2);
	REQUIRE(prog.failed == 0);

	// Re-plan now should skip both as UpToDate!
	auto plan2 = Planner::Plan(cat, bsa, mf, cfg, referenced, probeFn);
	REQUIRE(plan2.units.empty());
}

TEST_CASE("Two-stage Planner::PlanStage1 + ResolveBsaProbe matches Planner::Plan", "[planner]")
{
	TempDir root("plan_two_stage");
	const auto dataDir = root.path / "Data";
	const auto bsDir = dataDir / "CalienteTools" / "BodySlide";

	REQUIRE(WriteTestNif(bsDir / "ShapeData" / "Pack" / "loose.nif", { "Body" }, true));
	REQUIRE(WriteTestNif(bsDir / "ShapeData" / "Pack" / "bsa_morphed.nif", { "Body" }, true));
	REQUIRE(WriteTestNif(bsDir / "ShapeData" / "Pack" / "bsa_unmorphed.nif", { "Body" }, true));

	WriteTextFile(bsDir / "SliderSets" / "pack.osp", R"(<?xml version="1.0" encoding="UTF-8"?>
<SliderSetInfo version="1">
  <SliderSet name="LooseArmor">
    <DataFolder>Pack</DataFolder>
    <SourceFile>loose.nif</SourceFile>
    <OutputPath>meshes\armor\loose</OutputPath>
    <OutputFile GenWeights="true">Cuirass</OutputFile>
    <Shape target="Body">Body</Shape>
  </SliderSet>
  <SliderSet name="BsaMorphed">
    <DataFolder>Pack</DataFolder>
    <SourceFile>bsa_morphed.nif</SourceFile>
    <OutputPath>meshes\armor\bsam</OutputPath>
    <OutputFile GenWeights="true">Morphed</OutputFile>
    <Shape target="Body">Body</Shape>
  </SliderSet>
  <SliderSet name="BsaUnmorphed">
    <DataFolder>Pack</DataFolder>
    <SourceFile>bsa_unmorphed.nif</SourceFile>
    <OutputPath>meshes\armor\bsau</OutputPath>
    <OutputFile GenWeights="true">Unmorphed</OutputFile>
    <Shape target="Body">Body</Shape>
  </SliderSet>
</SliderSetInfo>)");

	std::vector<std::byte> dummy{ std::byte{ 1 } };
	REQUIRE(WriteTestBsa(dataDir / "Armors.bsa", {
		{ "meshes\\armor\\bsam\\morphed_0.nif", dummy },
		{ "meshes\\armor\\bsau\\unmorphed_0.nif", dummy }
	}));

	auto loc = ProjectLocator::Locate(dataDir);
	Catalog cat;
	REQUIRE(cat.Scan(loc));
	cat.ResolveConflicts({}, PathUtil::PathToUtf8(dataDir));

	BsaIndex bsa;
	bsa.Build(dataDir);
	Manifest mf;

	PlannerConfig cfg;
	cfg.dataDir = dataDir;
	cfg.projectPath = bsDir;
	cfg.buildTriMorphs = true;
	cfg.overrideUnmorphedBsa = true;

	std::unordered_set<std::string> referenced = {
		"meshes\\armor\\loose\\cuirass",
		"meshes\\armor\\bsam\\morphed",
		"meshes\\armor\\bsau\\unmorphed"
	};

	auto probeFn = [](const std::string& relNif) -> ProbeResult {
		if (relNif == "meshes\\armor\\bsam\\morphed_0.nif") {
			return ProbeResult{ true, true, "armor\\bsam\\Morphed.tri", true };
		}
		if (relNif == "meshes\\armor\\bsau\\unmorphed_0.nif") {
			return ProbeResult{ true, false, "", false };
		}
		return ProbeResult{ false, false, "", false };
	};

	auto single = Planner::Plan(cat, bsa, mf, cfg, referenced, probeFn);
	auto stage1 = Planner::PlanStage1(cat, bsa, mf, cfg, referenced);
	REQUIRE(stage1.partial.units.size() == 1);
	REQUIRE(stage1.pendingBsaProbes.size() == 2);

	for (const auto& item : stage1.pendingBsaProbes) {
		Planner::ResolveBsaProbe(item, probeFn(item.probeRelNif), cfg.overrideUnmorphedBsa, stage1.partial);
	}
	Planner::FinalizePlanOrder(stage1.partial);

	REQUIRE(stage1.partial.units.size() == single.units.size());
	REQUIRE(stage1.partial.skipped.size() == single.skipped.size());
	for (std::size_t i = 0; i < single.units.size(); ++i) {
		REQUIRE(stage1.partial.units[i].setEntry->name == single.units[i].setEntry->name);
	}
}

TEST_CASE("Planner LooseFilePolicy handles All, Unmorphed, Protect and skin priority", "[planner]")
{
	TempDir root("plan_loose_policy");
	const auto dataDir = root.path / "Data";
	const auto bsDir = dataDir / "CalienteTools" / "BodySlide";

	REQUIRE(WriteTestNif(bsDir / "ShapeData" / "Pack" / "body.nif", { "Body" }, true));
	REQUIRE(WriteTestNif(bsDir / "ShapeData" / "Pack" / "unmorphed.nif", { "Body" }, true));
	REQUIRE(WriteTestNif(bsDir / "ShapeData" / "Pack" / "morphed.nif", { "Body" }, true));

	WriteTextFile(bsDir / "SliderSets" / "pack.osp", R"(<?xml version="1.0" encoding="UTF-8"?>
<SliderSetInfo version="1">
  <SliderSet name="TestBody">
    <DataFolder>Pack</DataFolder>
    <SourceFile>body.nif</SourceFile>
    <OutputPath>meshes\actors\character\character assets</OutputPath>
    <OutputFile GenWeights="true">femalebody</OutputFile>
    <Shape target="Body">Body</Shape>
  </SliderSet>
  <SliderSet name="UnmorphedArmor">
    <DataFolder>Pack</DataFolder>
    <SourceFile>unmorphed.nif</SourceFile>
    <OutputPath>meshes\armor\unmorphed</OutputPath>
    <OutputFile GenWeights="true">Cuirass</OutputFile>
    <Shape target="Body">Body</Shape>
  </SliderSet>
  <SliderSet name="MorphedArmor">
    <DataFolder>Pack</DataFolder>
    <SourceFile>morphed.nif</SourceFile>
    <OutputPath>meshes\armor\morphed</OutputPath>
    <OutputFile GenWeights="true">Cuirass</OutputFile>
    <Shape target="Body">Body</Shape>
  </SliderSet>
</SliderSetInfo>)");

	// Foreign loose NIFs for all three
	REQUIRE(WriteTestNif(dataDir / "meshes" / "actors" / "character" / "character assets" / "femalebody_0.nif", { "Body" }, true));
	REQUIRE(WriteTestNif(dataDir / "meshes" / "actors" / "character" / "character assets" / "femalebody_1.nif", { "Body" }, true));
	REQUIRE(WriteTestNif(dataDir / "meshes" / "armor" / "unmorphed" / "cuirass_0.nif", { "Body" }, true));
	REQUIRE(WriteTestNif(dataDir / "meshes" / "armor" / "unmorphed" / "cuirass_1.nif", { "Body" }, true));

	// MorphedArmor has foreign loose NIFs WITH BODYTRI + .tri
	auto writeMorphedLoose = [&](const std::filesystem::path& p) {
		nifly::NifFile nif;
		std::ifstream in(bsDir / "ShapeData" / "Pack" / "morphed.nif", std::ios::binary);
		REQUIRE(nif.Load(in) == 0);
		auto* shape = nif.FindBlockByName<nifly::NiShape>("Body");
		REQUIRE(shape != nullptr);
		auto extra = std::make_unique<nifly::NiStringExtraData>();
		extra->name.get() = "BODYTRI";
		extra->stringData.get() = "armor\\morphed\\Cuirass.tri";
		nif.AssignExtraData(shape, std::move(extra));
		std::filesystem::create_directories(p.parent_path());
		std::ofstream out(p, std::ios::binary);
		REQUIRE(nif.Save(out) == 0);
	};
	writeMorphedLoose(dataDir / "meshes" / "armor" / "morphed" / "cuirass_0.nif");
	writeMorphedLoose(dataDir / "meshes" / "armor" / "morphed" / "cuirass_1.nif");
	WriteTextFile(dataDir / "meshes" / "armor" / "morphed" / "cuirass.tri", "dummy");

	auto loc = ProjectLocator::Locate(dataDir);
	Catalog cat;
	REQUIRE(cat.Scan(loc));
	cat.ResolveConflicts({}, PathUtil::PathToUtf8(dataDir));
	BsaIndex bsa;
	Manifest mf;

	std::unordered_set<std::string> referenced = {
		"meshes\\actors\\character\\character assets\\femalebody",
		"meshes\\armor\\unmorphed\\cuirass",
		"meshes\\armor\\morphed\\cuirass"
	};

	PlannerConfig cfg;
	cfg.dataDir = dataDir;
	cfg.projectPath = bsDir;
	cfg.buildTriMorphs = true;

	// 1. Protect: skips all 3 as ForeignFile
	cfg.looseFilePolicy = LooseFilePolicy::Protect;
	auto pProtect = Planner::Plan(cat, bsa, mf, cfg, referenced, {});
	REQUIRE(pProtect.units.empty());
	REQUIRE(pProtect.skipped.size() == 3);

	// 2. Unmorphed: builds TestBody + UnmorphedArmor, skips MorphedArmor
	cfg.looseFilePolicy = LooseFilePolicy::Unmorphed;
	auto pUnmorphed = Planner::Plan(cat, bsa, mf, cfg, referenced, {});
	REQUIRE(pUnmorphed.units.size() == 2);
	REQUIRE(pUnmorphed.units[0].setEntry->name == "TestBody");
	REQUIRE(pUnmorphed.units[0].priority == 0);
	REQUIRE(pUnmorphed.units[0].allowForeignOverwrite);

	// 3. All: builds all 3 with TestBody first (priority 0)
	cfg.looseFilePolicy = LooseFilePolicy::All;
	auto pAll = Planner::Plan(cat, bsa, mf, cfg, referenced, {});
	REQUIRE(pAll.units.size() == 3);
	REQUIRE(pAll.units[0].setEntry->name == "TestBody");
	REQUIRE(pAll.units[0].priority == 0);
	REQUIRE(pAll.units[1].priority == 1);
	REQUIRE(pAll.units[2].priority == 1);
}
