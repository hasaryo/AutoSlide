// SPDX-License-Identifier: GPL-3.0-or-later
#include <catch2/catch.hpp>

#include "SyntheticFixtures.h"
#include "bodyslide/AutoConform.h"
#include "bodyslide/BuildPipeline.h"
#include "core/BsaIndex.h"
#include "core/Catalog.h"
#include "core/Manifest.h"
#include "core/PathUtil.h"
#include "core/Planner.h"
#include "core/Writer.h"

#include <NifFile.hpp>

#include <cmath>
#include <filesystem>
#include <fstream>

using namespace AutoSlide;
using namespace AutoSlide::TestFixtures;

namespace
{
	bool WriteSkinnedSseNif(
		const std::filesystem::path& filePath,
		const std::string& shapeName,
		const std::vector<nifly::Vector3>& verts,
		const std::vector<nifly::Triangle>& tris,
		const std::vector<std::string>& boneNames,
		const nifly::MatTransform& globalToSkin = nifly::MatTransform(),
		const std::string& extraDataName = "",
		const std::string& extraDataVal = "",
		const std::string& bodyTriVal = "")
	{
		std::filesystem::create_directories(filePath.parent_path());

		nifly::NifFile nif;
		nifly::NiVersion ver(nifly::V20_2_0_7, 12, 100u);
		nif.Create(ver);

		std::vector<nifly::Vector2> uvs(verts.size(), nifly::Vector2(0.5f, 0.5f));
		auto* shape = nif.CreateShapeFromData(shapeName, &verts, &tris, &uvs);
		if (!shape) {
			return false;
		}

		nif.CreateSkinning(shape);
		std::vector<int> boneIds;
		for (const auto& bn : boneNames) {
			auto* node = nif.AddNode(bn, nifly::MatTransform());
			if (node) {
				boneIds.push_back(static_cast<int>(nif.GetBlockID(node)));
			}
		}
		nif.SetShapeBoneIDList(shape, boneIds);
		if (!boneIds.empty()) {
			std::unordered_map<std::uint16_t, float> weights;
			for (std::uint16_t vi = 0; vi < static_cast<std::uint16_t>(verts.size()); ++vi) {
				weights[vi] = 1.0f;
			}
			nif.SetShapeBoneWeights(shapeName, 0, weights);
		}
		nif.SetShapeTransformGlobalToSkin(shape, globalToSkin);

		if (!extraDataName.empty()) {
			auto ed = std::make_unique<nifly::NiStringExtraData>();
			ed->name.get() = extraDataName;
			ed->stringData.get() = extraDataVal;
			nif.AssignExtraData(nif.GetRootNode(), std::move(ed));
		}
		if (!bodyTriVal.empty()) {
			auto bt = std::make_unique<nifly::NiStringExtraData>();
			bt->name.get() = "BODYTRI";
			bt->stringData.get() = bodyTriVal;
			nif.AssignExtraData(shape, std::move(bt));
		}

		std::ofstream out(filePath, std::ios::binary | std::ios::trunc);
		return out.is_open() && nif.Save(out) == 0;
	}
}

TEST_CASE("AutoConform transfers morphs, preserves HDT extra data, and welds UV seams", "[autoconform]")
{
	TempDir tmp("autoconform_basic");
	const auto projectDir = tmp.path / "CalienteTools" / "BodySlide";
	const auto dataDir = tmp.path / "Data";

	// Synthetic reference body: 4-vert quad at z=80 with a non-zero Breasts slider
	const std::vector<nifly::Vector3> refVerts = {
		{ -5.0f, -5.0f, 80.0f },
		{  5.0f, -5.0f, 80.0f },
		{  5.0f,  5.0f, 80.0f },
		{ -5.0f,  5.0f, 80.0f }
	};
	const std::vector<nifly::Triangle> quadTris = { { 0, 1, 2 }, { 0, 2, 3 } };

	const auto refNifPath = projectDir / "ShapeData" / "RefBody" / "RefBody.nif";
	REQUIRE(WriteSkinnedSseNif(refNifPath, "RefShape", refVerts, quadTris, { "NPC Spine2 [Spn2]" }));

	const auto refOsdPath = projectDir / "ShapeData" / "RefBody" / "RefBody.osd";
	REQUIRE(WriteTextFile(projectDir / "SliderSets" / "RefBody.osp",
		"<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
		"<SliderSetInfo version=\"1\">\n"
		"  <SliderSet name=\"Test Ref Body\">\n"
		"    <DataFolder>RefBody</DataFolder>\n"
		"    <SourceFile>RefBody.nif</SourceFile>\n"
		"    <OutputPath>meshes\\actors\\character\\character assets</OutputPath>\n"
		"    <OutputFile GenWeights=\"true\">femalebody</OutputFile>\n"
		"    <Shape target=\"RefTarget\">RefShape</Shape>\n"
		"    <Slider name=\"Breasts\" invert=\"false\" small=\"0\" big=\"0\">\n"
		"      <Data name=\"RefTargetBreasts\" target=\"RefTarget\" local=\"true\">RefBody.osd\\RefTargetBreasts</Data>\n"
		"    </Slider>\n"
		"  </SliderSet>\n"
		"</SliderSetInfo>\n"));

	REQUIRE(WriteTestOsd(refOsdPath, {
		{ "RefTargetBreasts", {
			{ 0, { 0.0f, -2.0f, 0.0f } },
			{ 1, { 0.0f, -2.0f, 0.0f } },
			{ 2, { 0.0f, -2.0f, 0.0f } },
			{ 3, { 0.0f, -2.0f, 0.0f } }
		} }
	}));

	ProjectLocation loc;
	loc.projectPath = projectDir;
	loc.found = true;
	Catalog cat;
	REQUIRE(cat.Scan(loc));
	cat.ResolveConflicts({}, PathUtil::PathToUtf8(dataDir));
	const auto* refEntry = cat.FindSetByName("Test Ref Body");
	REQUIRE(refEntry != nullptr);

	ConformReference ref;
	std::string refErr;
	REQUIRE(ConformReference::Load(*refEntry, projectDir, ref, refErr));
	REQUIRE(ref.sliders.size() == 1);

	// Target armor with duplicate seam vertices (vert 3 and 4 share position) and non-identity skinTransform
	const std::vector<nifly::Vector3> armorVerts = {
		{ -4.0f, -4.0f, 70.0f },
		{  4.0f, -4.0f, 70.0f },
		{  4.0f,  4.0f, 70.0f },
		{ -4.0f,  4.0f, 70.0f },
		{ -4.0f,  4.0f, 70.0f }  // welded seam duplicate of vertex 3
	};
	const std::vector<nifly::Triangle> armorTris = { { 0, 1, 2 }, { 0, 2, 3 }, { 0, 2, 4 } };
	nifly::MatTransform gts;
	gts.translation = nifly::Vector3(0.0f, 0.0f, -10.0f);  // global->skin shifts z by -10 => skin->global shifts z by +10 (to z=80)

	const std::string stem = "meshes\\armor\\test\\cuirass";
	REQUIRE(WriteSkinnedSseNif(
		dataDir / (stem + "_0.nif"),
		"ArmorBody",
		armorVerts,
		armorTris,
		{ "NPC Spine2 [Spn2]" },
		gts,
		"HDT Skinned Mesh Physics Object",
		"Data\\SKSE\\Plugins\\hdtSkinnedMeshConfigs\\test.xml"));
	REQUIRE(WriteSkinnedSseNif(
		dataDir / (stem + "_1.nif"),
		"ArmorBody",
		armorVerts,
		armorTris,
		{ "NPC Spine2 [Spn2]" },
		gts,
		"HDT Skinned Mesh Physics Object",
		"Data\\SKSE\\Plugins\\hdtSkinnedMeshConfigs\\test.xml"));

	ConformRequest creq;
	creq.outputStem = stem;
	creq.layout = OutputNifLayout::GenWeights;
	creq.dataDir = dataDir;
	creq.reference = &ref;
	creq.fingerprint = "abcd1234abcd1234";

	auto res = AutoConform::ConformInMemory(creq);
	REQUIRE(res.status == ConformInMemoryResult::Status::Ok);
	REQUIRE(res.hasTri);
	REQUIRE(res.conformedShapes == 1);
	REQUIRE(res.conformedSliders == 1);

	CommitRequest wreq;
	wreq.dataDir = dataDir;
	wreq.outputStem = stem;
	wreq.genWeights = true;
	wreq.explicitLayout = OutputNifLayout::GenWeights;
	wreq.allowForeignOverwrite = true;
	wreq.nifBig = &res.nifBig;
	wreq.nifSmall = &res.nifSmall;
	wreq.tri = &res.tri;

	auto cres = Writer::CommitUnit(wreq);
	REQUIRE(cres.status == CommitStatus::Ok);
	REQUIRE(cres.committedFileStamps.size() == 3);

	// Verify HDT extra data, BODYTRI, and AutoSlide marker preserved in output _0/_1 NIFs
	nifly::NifFile outNif;
	std::ifstream inCheck(dataDir / (stem + "_1.nif"), std::ios::binary);
	REQUIRE(outNif.Load(inCheck) == 0);
	bool foundHdt = false;
	bool foundBodyTri = false;
	bool foundMarker = false;
	for (uint32_t id = 0; id < outNif.GetHeader().GetNumBlocks(); ++id) {
		if (auto* sd = outNif.GetHeader().GetBlock<nifly::NiStringExtraData>(id)) {
			if (sd->name.get() == "HDT Skinned Mesh Physics Object") foundHdt = true;
			if (sd->name.get() == "BODYTRI" && sd->stringData.get() == "armor\\test\\cuirass.tri") foundBodyTri = true;
			if (sd->name.get() == "AutoSlide" && sd->stringData.get() == "v1;fp=abcd1234abcd1234") foundMarker = true;
		}
	}
	REQUIRE(foundHdt);
	REQUIRE(foundBodyTri);
	REQUIRE(foundMarker);

	// Verify TRIP .tri has Breasts morph with matching welded seam deltas on verts 3 and 4
	TriFile outTri;
	REQUIRE(outTri.Read(PathUtil::PathToUtf8(dataDir / (stem + ".tri"))));
	const auto morph = outTri.GetMorph("ArmorBody", "Breasts");
	REQUIRE(morph != nullptr);
	REQUIRE(morph->offsets.at(3).y == Approx(morph->offsets.at(4).y).margin(1e-4f));
	REQUIRE(morph->offsets.at(0).y == Approx(-2.0f).margin(1e-4f));
}

TEST_CASE("AutoConform skips non-humanoid bones and already-morphed foreign NIFs", "[autoconform]")
{
	TempDir tmp("autoconform_skip");
	const auto projectDir = tmp.path / "CalienteTools" / "BodySlide";
	const auto dataDir = tmp.path / "Data";

	const std::vector<nifly::Vector3> refVerts = {
		{ -5.0f, -5.0f, 80.0f }, { 5.0f, -5.0f, 80.0f }, { 5.0f, 5.0f, 80.0f }, { -5.0f, 5.0f, 80.0f }
	};
	const std::vector<nifly::Triangle> quadTris = { { 0, 1, 2 }, { 0, 2, 3 } };
	REQUIRE(WriteSkinnedSseNif(projectDir / "ShapeData" / "RefBody" / "RefBody.nif", "RefShape", refVerts, quadTris, { "NPC Spine2 [Spn2]" }));
	REQUIRE(WriteTextFile(projectDir / "SliderSets" / "RefBody.osp",
		"<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
		"<SliderSetInfo version=\"1\">\n"
		"  <SliderSet name=\"Test Ref Body\">\n"
		"    <DataFolder>RefBody</DataFolder>\n"
		"    <SourceFile>RefBody.nif</SourceFile>\n"
		"    <OutputPath>meshes\\actors\\character\\character assets</OutputPath>\n"
		"    <OutputFile GenWeights=\"true\">femalebody</OutputFile>\n"
		"    <Shape target=\"RefTarget\">RefShape</Shape>\n"
		"    <Slider name=\"Breasts\" invert=\"false\" small=\"0\" big=\"0\">\n"
		"      <Data name=\"RefTargetBreasts\" target=\"RefTarget\" local=\"true\">RefBody.osd\\RefTargetBreasts</Data>\n"
		"    </Slider>\n"
		"  </SliderSet>\n"
		"</SliderSetInfo>\n"));
	REQUIRE(WriteTestOsd(projectDir / "ShapeData" / "RefBody" / "RefBody.osd", {
		{ "RefTargetBreasts", { { 0, { 0.0f, -1.0f, 0.0f } } } }
	}));

	ProjectLocation loc;
	loc.projectPath = projectDir;
	loc.found = true;
	Catalog cat;
	REQUIRE(cat.Scan(loc));
	cat.ResolveConflicts({}, PathUtil::PathToUtf8(dataDir));
	ConformReference ref;
	std::string err;
	REQUIRE(ConformReference::Load(*cat.FindSetByName("Test Ref Body"), projectDir, ref, err));

	// 1. Non-humanoid bone (e.g. helmet / hair bone) -> NotEligible
	const std::string helmStem = "meshes\\armor\\test\\helmet";
	REQUIRE(WriteSkinnedSseNif(dataDir / (helmStem + ".nif"), "Helm", refVerts, quadTris, { "NPC Head [Head]" }));
	ConformRequest req1;
	req1.outputStem = helmStem;
	req1.layout = OutputNifLayout::SingleNoSuffix;
	req1.dataDir = dataDir;
	req1.reference = &ref;
	REQUIRE(AutoConform::ConformInMemory(req1).status == ConformInMemoryResult::Status::NotEligible);

	// 2. Foreign NIF already carrying BODYTRI + existing .tri -> AlreadyMorphed
	const std::string morphedStem = "meshes\\armor\\test\\already";
	REQUIRE(WriteSkinnedSseNif(
		dataDir / (morphedStem + ".nif"), "Body", refVerts, quadTris, { "NPC Spine2 [Spn2]" },
		nifly::MatTransform(), "", "", "armor\\test\\already.tri"));
	REQUIRE(WriteTextFile(dataDir / (morphedStem + ".tri"), "TRIP"));
	ConformRequest req2;
	req2.outputStem = morphedStem;
	req2.layout = OutputNifLayout::SingleNoSuffix;
	req2.dataDir = dataDir;
	req2.reference = &ref;
	REQUIRE(AutoConform::ConformInMemory(req2).status == ConformInMemoryResult::Status::AlreadyMorphed);
}

TEST_CASE("Planner filters AutoConform stems by ArmaStemMeta and uses ManifestFileStamp fast-path", "[autoconform][planner]")
{
	TempDir tmp("autoconform_planner");
	const auto dataDir = tmp.path / "Data";
	const auto projectDir = dataDir / "CalienteTools" / "BodySlide";

	REQUIRE(WriteTextFile(projectDir / "SliderSets" / "Empty.osp",
		"<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n<SliderSetInfo version=\"1\"></SliderSetInfo>\n"));

	ProjectLocation loc;
	loc.projectPath = projectDir;
	loc.found = true;
	Catalog cat;
	REQUIRE(cat.Scan(loc));
	cat.ResolveConflicts({}, PathUtil::PathToUtf8(dataDir));
	BsaIndex bsa;
	Manifest manifest;

	const std::string armorStem = "meshes\\armor\\bloodborne\\coat";
	const std::string helmStem = "meshes\\armor\\bloodborne\\hat";
	const std::string worldStem = "meshes\\armor\\bloodborne\\coat_gnd";
	REQUIRE(WriteTestNif(dataDir / (armorStem + "_0.nif")));
	REQUIRE(WriteTestNif(dataDir / (armorStem + "_1.nif")));
	REQUIRE(WriteTestNif(dataDir / (helmStem + ".nif")));
	REQUIRE(WriteTestNif(dataDir / (worldStem + ".nif")));

	std::unordered_map<std::string, ArmaStemMeta> stemMeta;
	stemMeta[armorStem] = ArmaStemMeta{ true, false, false, false, true, (1u << 2) };   // Slot 32 Body, Female, NPC -> ELIGIBLE
	stemMeta[helmStem]  = ArmaStemMeta{ true, false, false, false, true, (1u << 0) };   // Slot 30 Head -> SKIP
	stemMeta[worldStem] = ArmaStemMeta{ true, false, true,  true,  true, (1u << 2) };   // WorldModelOnly -> SKIP

	PlannerConfig cfg;
	cfg.dataDir = dataDir;
	cfg.projectPath = projectDir;
	cfg.autoConform = true;
	cfg.autoConformBsa = false;
	cfg.femaleRefSetName = "CBBE 3BBB Body Amazing";
	cfg.femaleRefFp = "1111222233334444";

	std::unordered_set<std::string> refs = { armorStem, helmStem, worldStem };
	auto stage1 = Planner::PlanStage1(cat, bsa, manifest, cfg, refs, &stemMeta);
	REQUIRE(stage1.partial.units.size() == 1);
	REQUIRE(stage1.partial.units[0].kind == UnitKind::AutoConform);
	REQUIRE(stage1.partial.units[0].outputStem == armorStem);
	REQUIRE(stage1.partial.units[0].layout == OutputNifLayout::GenWeights);

	// Simulate commit + manifest fileStamps -> repeat PlanStage1 must skip via fast-path
	REQUIRE(WriteTextFile(dataDir / (armorStem + ".tri"), "TRIP"));
	ManifestEntry me;
	me.setName = "AutoConform";
	me.fingerprint = stage1.partial.units[0].fingerprint;
	for (const auto& rel : { armorStem + "_0.nif", armorStem + "_1.nif", armorStem + ".tri" }) {
		const auto fp = dataDir / PathUtil::Utf8Path(rel);
		me.fileStamps.push_back(ManifestFileStamp{
			PathUtil::NormalizeDataRelPath(rel),
			static_cast<std::uint64_t>(std::filesystem::file_size(fp)),
			static_cast<std::int64_t>(std::filesystem::last_write_time(fp).time_since_epoch().count())
		});
	}
	manifest.Upsert(armorStem, std::move(me));

	auto stage2 = Planner::PlanStage1(cat, bsa, manifest, cfg, refs, &stemMeta);
	REQUIRE(stage2.partial.units.empty());
	REQUIRE(stage2.partial.skipped.size() == 1);
	REQUIRE(stage2.partial.skipped[0].reason == SkipReason::UpToDate);
	REQUIRE(stage2.partial.skipped[0].detail == "Manifest file stamps match");
}

TEST_CASE("AutoConform leaves alone a stem whose files a BodySlide set writes", "[autoconform][planner]")
{
	TempDir tmp("autoconform_set_output");
	const auto dataDir = tmp.path / "Data";
	const auto projectDir = dataDir / "CalienteTools" / "BodySlide";

	// A GenWeights set writes gauntlets_0.nif and gauntlets_1.nif. Something also reads "gauntlets_1" as
	// an armor stem of its own; conforming it would overwrite the set's gauntlets_1.nif on every launch.
	REQUIRE(WriteTextFile(projectDir / "SliderSets" / "gauntlets.osp",
		MakeOsp("Gauntlets", "gauntlets.nif", "meshes\\armor\\imperial\\m", "gauntlets", "Hands", "hands.osd", "Muscle", "Muscle")));

	ProjectLocation loc;
	loc.projectPath = projectDir;
	loc.found = true;
	Catalog cat;
	REQUIRE(cat.Scan(loc));
	cat.ResolveConflicts({}, PathUtil::PathToUtf8(dataDir));

	const std::string setStem = "meshes\\armor\\imperial\\m\\gauntlets";
	const std::string clashStem = setStem + "_1";
	REQUIRE(cat.WinnersByStem().contains(setStem));
	REQUIRE(WriteTestNif(dataDir / (setStem + "_0.nif")));
	REQUIRE(WriteTestNif(dataDir / (setStem + "_1.nif")));

	std::unordered_map<std::string, ArmaStemMeta> stemMeta;
	stemMeta[clashStem] = ArmaStemMeta{ false, true, false, false, true, (1u << 3) };  // Slot 33 Hands, Male, NPC

	PlannerConfig cfg;
	cfg.dataDir = dataDir;
	cfg.projectPath = projectDir;
	cfg.autoConform = true;
	cfg.autoConformBsa = false;
	cfg.maleRefSetName = "HIMBO";
	cfg.maleRefFp = "1111222233334444";

	const auto stage1 = Planner::PlanStage1(cat, BsaIndex{}, Manifest{}, cfg, { clashStem }, &stemMeta);
	REQUIRE(std::ranges::none_of(stage1.partial.units, [](const PlannedUnit& u) { return u.kind == UnitKind::AutoConform; }));
	REQUIRE(std::ranges::any_of(stage1.partial.skipped, [&](const SkippedUnit& s) {
		return s.outputStem == clashStem && s.reason == SkipReason::SetOutput;
	}));
}
