// SPDX-License-Identifier: GPL-3.0-or-later
#include <catch2/catch.hpp>

#include "SyntheticFixtures.h"
#include "core/BsaIndex.h"
#include "core/Manifest.h"
#include "core/PathUtil.h"
#include "core/Writer.h"

#include <fstream>
#include <sstream>

using namespace AutoSlide;
using namespace AutoSlide::TestFixtures;

TEST_CASE("BsaIndex indexes SSE archives and releases file handles immediately", "[bsa]")
{
	TempDir root("bsa");
	const auto dataDir = root.path / "Data";
	const auto bsaPath = dataDir / "TestMod.bsa";

	std::vector<std::byte> dummy{ std::byte{ 0x4E }, std::byte{ 0x49 }, std::byte{ 0x46 } };
	REQUIRE(WriteTestBsa(bsaPath, {
		{ "meshes\\armor\\iron\\cuirass_0.nif", dummy },
		{ "meshes\\armor\\iron\\cuirass_1.nif", dummy }
	}));

	BsaIndex index;
	index.Build(dataDir);
	REQUIRE(index.ArchiveCount() == 1);
	REQUIRE(index.EntryCount() == 2);
	REQUIRE(index.Contains("meshes\\armor\\iron\\cuirass_0.nif"));
	REQUIRE(index.Contains("MESHES/ARMOR/IRON/CUIRASS_1.NIF"));
	REQUIRE_FALSE(index.Contains("meshes\\armor\\iron\\missing_0.nif"));

	// Verify archive file handle is NOT locked while BsaIndex is alive
	std::error_code ec;
	REQUIRE(std::filesystem::remove(bsaPath, ec));
	REQUIRE_FALSE(ec);
}

TEST_CASE("Writer protects foreign files, cleans stale temps, and detects foreign body mismatch", "[writer]")
{
	TempDir root("writer");
	const auto dataDir = root.path / "Data";
	const auto bsDir = dataDir / "CalienteTools" / "BodySlide";

	// 1. Stale temp cleanup
	const auto armorDir = dataDir / "meshes" / "armor" / "guard";
	WriteTextFile(armorDir / "cuirass_0.nif.autoslide.tmp", "stale");
	WriteTextFile(armorDir / "keep.txt", "keep");
	REQUIRE(Writer::CleanupStaleTempFiles({ armorDir }) == 1);
	REQUIRE_FALSE(std::filesystem::exists(armorDir / "cuirass_0.nif.autoslide.tmp"));
	REQUIRE(std::filesystem::exists(armorDir / "keep.txt"));

	// 2. Foreign file rule: unmarked loose NIF is protected
	REQUIRE(WriteTestNif(armorDir / "cuirass_0.nif", { "Body" }, true));
	REQUIRE(Writer::ReadAutoSlideMarker(armorDir / "cuirass_0.nif").ownership == FileOwnership::Foreign);

	nifly::NifFile nifBig, nifSmall;
	nifBig.Create(nifly::NiVersion(nifly::V20_2_0_7, 12, 100));
	nifSmall.Create(nifly::NiVersion(nifly::V20_2_0_7, 12, 100));
	BuildPipeline::StampAutoSlideMarker(nifBig, "abcd");
	BuildPipeline::StampAutoSlideMarker(nifSmall, "abcd");

	CommitRequest creq;
	creq.dataDir = dataDir;
	creq.outputStem = "meshes\\armor\\guard\\cuirass";
	creq.genWeights = true;
	creq.allowForeignOverwrite = false;
	creq.nifBig = &nifBig;
	creq.nifSmall = &nifSmall;
	auto blocked = Writer::CommitUnit(creq);
	REQUIRE(blocked.status == CommitStatus::ForeignFileProtected);

	// 3. Foreign body zeroed mismatch detection
	REQUIRE(WriteTestNif(bsDir / "ShapeData" / "Body" / "body.nif", { "BaseBody" }, true));
	const auto bodyOsp = bsDir / "SliderSets" / "body.osp";
	WriteTextFile(bodyOsp, R"(<?xml version="1.0" encoding="UTF-8"?>
<SliderSetInfo version="1">
  <SliderSet name="FemaleBody">
    <DataFolder>Body</DataFolder>
    <SourceFile>body.nif</SourceFile>
    <OutputPath>meshes\actors\character\character assets</OutputPath>
    <OutputFile GenWeights="true">femalebody</OutputFile>
    <Shape target="BaseBody">BaseBody</Shape>
  </SliderSet>
</SliderSetInfo>)");

	// Create a foreign loose body NIF with a shifted vertex
	const auto looseBody = dataDir / "meshes" / "actors" / "character" / "character assets" / "femalebody_1.nif";
	std::filesystem::create_directories(looseBody.parent_path());
	{
		nifly::NifFile shifted;
		shifted.Create(nifly::NiVersion(nifly::V20_2_0_7, 12, 100));
		std::vector<nifly::Vector3> v = { { 5.0f, 0.0f, 0.0f }, { 1.0f, 0.0f, 0.0f }, { 1.0f, 1.0f, 0.0f }, { 0.0f, 1.0f, 0.0f } };
		std::vector<nifly::Triangle> t = { { 0, 1, 2 }, { 0, 2, 3 } };
		std::vector<nifly::Vector2> uv = { { 0, 0 }, { 1, 0 }, { 1, 1 }, { 0, 1 } };
		shifted.CreateShapeFromData("BaseBody", &v, &t, &uv);
		std::ofstream out(looseBody, std::ios::binary);
		shifted.Save(out);
	}

	BuildRequest bodyReq;
	bodyReq.setName = "FemaleBody";
	bodyReq.sourceOspFile = PathUtil::PathToUtf8(bodyOsp);
	bodyReq.projectPath = PathUtil::PathToUtf8(bsDir);
	auto mismatch = Writer::CheckInstalledBodyMismatch(looseBody, bodyReq);
	REQUIRE(mismatch.mismatchDetected);
	REQUIRE(mismatch.maxDelta > 4.0f);
}

TEST_CASE("Manifest saves atomically and reloads", "[manifest]")
{
	TempDir root("manifest");
	const auto mfPath = root.path / "Data" / "SKSE" / "Plugins" / "AutoSlide" / "manifest.json";

	Manifest mf;
	mf.Upsert("meshes\\armor\\iron\\cuirass", ManifestEntry{
		"IronCuirass",
		"iron.osp",
		"0123456789abcdef",
		"",
		{ "meshes\\armor\\iron\\cuirass_0.nif" },
		"2026-12-09T00:00:00Z"
	});
	REQUIRE(mf.SaveAtomic(mfPath));

	Manifest loaded;
	REQUIRE(loaded.Load(mfPath));
	auto found = loaded.Find("MESHES/ARMOR/IRON/CUIRASS");
	REQUIRE(found.has_value());
	REQUIRE(found->fingerprint == "0123456789abcdef");

	// A set name that is not valid UTF-8 (written in another code page by its mod) must not throw
	mf.Upsert("meshes\\armor\\coat", ManifestEntry{ "M\xE4ntel", "", "fedcba9876543210", "", {}, "" });
	REQUIRE(mf.SaveAtomic(mfPath));
	REQUIRE(loaded.Load(mfPath));
	REQUIRE(loaded.Find("meshes\\armor\\coat")->fingerprint == "fedcba9876543210");
}

TEST_CASE("Writer::InspectNifStream inspects AutoSlide marker, BODYTRI, non-root marker, and corrupt NIFs safely", "[writer]")
{
	TempDir root("inspect_nif");
	const auto dataDir = root.path / "Data";

	// 1. Foreign NIF (no AutoSlide, no BODYTRI)
	const auto foreignPath = dataDir / "foreign.nif";
	REQUIRE(WriteTestNif(foreignPath, { "Body" }, true));
	{
		std::ifstream in(foreignPath, std::ios::binary);
		auto meta = Writer::InspectNifStream(in, true, true);
		REQUIRE(meta.valid);
		REQUIRE_FALSE(meta.hasAutoSlideMarker);
		REQUIRE_FALSE(meta.hasBodyTri);
	}
	REQUIRE(Writer::ReadAutoSlideMarker(foreignPath).ownership == FileOwnership::Foreign);

	// 2. Owned NIF with root AutoSlide marker + shape BODYTRI
	const auto ownedPath = dataDir / "owned.nif";
	{
		nifly::NifFile nif;
		std::ifstream in(foreignPath, std::ios::binary);
		REQUIRE(nif.Load(in) == 0);
		BuildPipeline::StampAutoSlideMarker(nif, "0123456789abcdef");
		auto* shape = nif.FindBlockByName<nifly::NiShape>("Body");
		REQUIRE(shape != nullptr);
		auto triExtra = std::make_unique<nifly::NiStringExtraData>();
		triExtra->name.get() = "BODYTRI";
		triExtra->stringData.get() = "armor\\test\\cuirass.tri";
		nif.AssignExtraData(shape, std::move(triExtra));
		std::ofstream out(ownedPath, std::ios::binary);
		REQUIRE(nif.Save(out) == 0);
	}
	{
		std::ifstream in(ownedPath, std::ios::binary);
		auto meta = Writer::InspectNifStream(in, true, true);
		REQUIRE(meta.valid);
		REQUIRE(meta.hasAutoSlideMarker);
		REQUIRE(meta.autoSlideFingerprint == "0123456789abcdef");
		REQUIRE(meta.hasBodyTri);
		REQUIRE(meta.bodyTriPath == "armor\\test\\cuirass.tri");
	}
	auto ownInfo = Writer::ReadAutoSlideMarker(ownedPath);
	REQUIRE(ownInfo.ownership == FileOwnership::Owned);
	REQUIRE(ownInfo.fingerprint == "0123456789abcdef");

	// 3. Non-root AutoSlide extra data must still report Foreign
	const auto nonRootPath = dataDir / "nonroot.nif";
	{
		nifly::NifFile nif;
		std::ifstream in(foreignPath, std::ios::binary);
		REQUIRE(nif.Load(in) == 0);
		auto* shape = nif.FindBlockByName<nifly::NiShape>("Body");
		REQUIRE(shape != nullptr);
		auto fakeExtra = std::make_unique<nifly::NiStringExtraData>();
		fakeExtra->name.get() = "AutoSlide";
		fakeExtra->stringData.get() = "v1;fp=deadbeef";
		nif.AssignExtraData(shape, std::move(fakeExtra));
		std::ofstream out(nonRootPath, std::ios::binary);
		REQUIRE(nif.Save(out) == 0);
	}
	REQUIRE(Writer::ReadAutoSlideMarker(nonRootPath).ownership == FileOwnership::Foreign);

	// 4. Corrupt / truncated NIF must report Corrupt without throwing
	const auto corruptPath = dataDir / "corrupt.nif";
	WriteTextFile(corruptPath, "Gamebryo File Format, Version 20.2.0.7\n\x07\x00\x02\x14\x01\x0c\x00\x00\x00");
	REQUIRE(Writer::ReadAutoSlideMarker(corruptPath).ownership == FileOwnership::Corrupt);

	std::istringstream garbage("not a nif at all");
	auto garbageMeta = Writer::InspectNifStream(garbage, true, true);
	REQUIRE_FALSE(garbageMeta.valid);
}

TEST_CASE("Manifest is left alone when nothing changed, so a mod manager's hardlink survives", "[manifest]")
{
	TempDir root("manifest_unchanged");
	const auto mfPath = root.path / "AutoSlide_Output" / "SKSE" / "Plugins" / "AutoSlide" / "manifest.json";
	const auto deployed = root.path / "Data" / "manifest.json";

	Manifest mf;
	mf.Upsert("meshes\\armor\\iron\\cuirass", ManifestEntry{ "IronCuirass", "", "0123456789abcdef", "", {}, "2026-12-09T00:00:00Z" });
	REQUIRE(mf.SaveAtomic(mfPath));

	// Vortex deploys the output mod's files into Data as hardlinks.
	std::filesystem::create_directories(deployed.parent_path());
	std::filesystem::create_hard_link(mfPath, deployed);
	REQUIRE(std::filesystem::hard_link_count(mfPath) == 2);

	REQUIRE(mf.SaveAtomic(mfPath));
	REQUIRE(std::filesystem::hard_link_count(mfPath) == 2);

	mf.Upsert("meshes\\armor\\iron\\boots", ManifestEntry{ "IronBoots", "", "fedcba9876543210", "", {}, "2026-12-09T00:00:00Z" });
	REQUIRE(mf.SaveAtomic(mfPath));
	Manifest loaded;
	REQUIRE(loaded.Load(mfPath));
	REQUIRE(loaded.Find("meshes\\armor\\iron\\boots").has_value());
}
