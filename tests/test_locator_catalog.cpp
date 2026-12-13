// SPDX-License-Identifier: GPL-3.0-or-later
#include <catch2/catch.hpp>

#include "SyntheticFixtures.h"
#include "core/Catalog.h"
#include "core/PathUtil.h"
#include "core/ProjectLocator.h"

using namespace AutoSlide;
using namespace AutoSlide::TestFixtures;

TEST_CASE("PathUtil normalizes Skyrim paths and stems", "[path]")
{
	REQUIRE(PathUtil::NormalizeMeshRelPath("Armor/Iron/Cuirass_0.nif") == "meshes\\armor\\iron\\cuirass_0.nif");
	REQUIRE(PathUtil::ExtractMeshStem("Data\\meshes\\Armor\\Iron\\Cuirass_1.nif") == "meshes\\armor\\iron\\cuirass");
	REQUIRE(PathUtil::ExtractMeshStem("meshes/Armor/Iron/Helmet.nif") == "meshes\\armor\\iron\\helmet");
	REQUIRE(PathUtil::GlobMatchInsens("meshes\\armor\\dav\\*.nif", "meshes\\armor\\dav\\variant_0.nif"));
	REQUIRE_FALSE(PathUtil::GlobMatchInsens("meshes\\armor\\dav\\*.nif", "meshes\\clothes\\rob_0.nif"));
}

TEST_CASE("ProjectLocator prefers virtual Data paths over Config.xml", "[locator]")
{
	TempDir root("locator");
	const auto dataDir = root.path / "Data";
	const auto calienteDir = dataDir / "CalienteTools" / "BodySlide";
	const auto toolsDir = dataDir / "Tools" / "BodySlide";
	const auto externalDir = root.path / "ExternalBodySlide";

	std::filesystem::create_directories(externalDir / "SliderSets");
	std::filesystem::create_directories(toolsDir / "SliderSets");

	WriteTextFile(
		calienteDir / "Config.xml",
		"<Config><ProjectPath>" + PathUtil::PathToUtf8(externalDir) + "</ProjectPath></Config>");

	// Without CalienteTools\BodySlide\SliderSets, Tools\BodySlide wins over Config.xml
	auto loc1 = ProjectLocator::Locate(dataDir);
	REQUIRE(loc1.found);
	REQUIRE(loc1.projectPath == toolsDir);

	// Adding CalienteTools\BodySlide\SliderSets makes it win over Tools\BodySlide
	std::filesystem::create_directories(calienteDir / "SliderSets");
	auto loc2 = ProjectLocator::Locate(dataDir);
	REQUIRE(loc2.found);
	REQUIRE(loc2.projectPath == calienteDir);

	// Explicit INI override wins over everything if it has SliderSets
	auto loc3 = ProjectLocator::Locate(dataDir, PathUtil::PathToUtf8(externalDir));
	REQUIRE(loc3.found);
	REQUIRE(loc3.projectPath == externalDir);
}

TEST_CASE("Catalog scans osp before xml (first-wins) and resolves conflicts across all 5 tiers", "[catalog]")
{
	TempDir root("catalog");
	const auto bsDir = root.path / "Data" / "CalienteTools" / "BodySlide";

	const std::string ospXml = R"(<?xml version="1.0" encoding="UTF-8"?>
<SliderSetInfo version="1">
  <SliderSet name="SetFromOsp">
    <DataFolder>Test</DataFolder>
    <SourceFile>test.nif</SourceFile>
    <OutputPath>meshes\armor\shared</OutputPath>
    <OutputFile GenWeights="true">Cuirass</OutputFile>
    <Shape target="Body">Body</Shape>
  </SliderSet>
  <SliderSet name="DupSet">
    <DataFolder>Test</DataFolder>
    <SourceFile>from_osp.nif</SourceFile>
    <OutputPath>meshes\armor\dup</OutputPath>
    <OutputFile GenWeights="true">Dup</OutputFile>
    <Shape target="Body">Body</Shape>
  </SliderSet>
</SliderSetInfo>)";

	const std::string xmlSet = R"(<?xml version="1.0" encoding="UTF-8"?>
<SliderSetInfo version="1">
  <SliderSet name="SetFromXml">
    <DataFolder>Test</DataFolder>
    <SourceFile>test.nif</SourceFile>
    <OutputPath>meshes\armor\shared</OutputPath>
    <OutputFile GenWeights="true">Cuirass</OutputFile>
    <Shape target="Body">Body</Shape>
  </SliderSet>
  <SliderSet name="SetFromXmlAffinity">
    <DataFolder>Test</DataFolder>
    <SourceFile>test.nif</SourceFile>
    <OutputPath>meshes\armor\shared</OutputPath>
    <OutputFile GenWeights="true">Cuirass</OutputFile>
    <Shape target="Body">Body</Shape>
  </SliderSet>
  <SliderSet name="DupSet">
    <DataFolder>Test</DataFolder>
    <SourceFile>from_xml.nif</SourceFile>
    <OutputPath>meshes\armor\dup</OutputPath>
    <OutputFile GenWeights="true">Dup</OutputFile>
    <Shape target="Body">Body</Shape>
  </SliderSet>
</SliderSetInfo>)";

	WriteTextFile(bsDir / "SliderSets" / "sets.osp", ospXml);
	WriteTextFile(bsDir / "SliderSets" / "sets.xml", xmlSet);

	WriteTextFile(bsDir / "SliderGroups" / "groups.xml", R"(<?xml version="1.0" encoding="UTF-8"?>
<SliderGroups>
  <Group name="CBBE 3BA">
    <Member name="SetFromXmlAffinity"/>
  </Group>
</SliderGroups>)");

	WriteTextFile(bsDir / "SliderPresets" / "presets.xml", R"(<?xml version="1.0" encoding="UTF-8"?>
<SliderPresets>
  <Preset name="TestPreset" set="CBBE Body">
    <Group name="CBBE 3BA"/>
    <SetSlider name="Breast" size="big" value="50"/>
  </Preset>
</SliderPresets>)");

	WriteTextFile(bsDir / "BodySlide.xml", "<BodySlideConfig><SelectedPreset>TestPreset</SelectedPreset></BodySlideConfig>");

	WriteTextFile(bsDir / "BuildSelection.xml", R"(<?xml version="1.0" encoding="UTF-8"?>
<BuildSelection>
  <OutputChoice path="meshes\armor\tier2\cuirass" choice="SetTier2"/>
  <Built path="meshes\armor\tier3\cuirass" folder="C:\FakeData\" set="SetTier3Old" preset="TestPreset" time="2026-01-01T00:00:00Z"/>
  <Built path="meshes\armor\tier3\cuirass" folder="C:\FakeData\" set="SetTier3New" preset="TestPreset" time="2026-06-01T00:00:00Z"/>
</BuildSelection>)");

	WriteTextFile(bsDir / "SliderSets" / "tiers.osp", R"(<?xml version="1.0" encoding="UTF-8"?>
<SliderSetInfo version="1">
  <SliderSet name="SetTier2First">
    <DataFolder>Test</DataFolder>
    <SourceFile>test.nif</SourceFile>
    <OutputPath>meshes\armor\tier2</OutputPath>
    <OutputFile GenWeights="true">Cuirass</OutputFile>
    <Shape target="Body">Body</Shape>
  </SliderSet>
  <SliderSet name="SetTier2">
    <DataFolder>Test</DataFolder>
    <SourceFile>test.nif</SourceFile>
    <OutputPath>meshes\armor\tier2</OutputPath>
    <OutputFile GenWeights="true">Cuirass</OutputFile>
    <Shape target="Body">Body</Shape>
  </SliderSet>
  <SliderSet name="SetTier3First">
    <DataFolder>Test</DataFolder>
    <SourceFile>test.nif</SourceFile>
    <OutputPath>meshes\armor\tier3</OutputPath>
    <OutputFile GenWeights="true">Cuirass</OutputFile>
    <Shape target="Body">Body</Shape>
  </SliderSet>
  <SliderSet name="SetTier3Old">
    <DataFolder>Test</DataFolder>
    <SourceFile>test.nif</SourceFile>
    <OutputPath>meshes\armor\tier3</OutputPath>
    <OutputFile GenWeights="true">Cuirass</OutputFile>
    <Shape target="Body">Body</Shape>
  </SliderSet>
  <SliderSet name="SetTier3New">
    <DataFolder>Test</DataFolder>
    <SourceFile>test.nif</SourceFile>
    <OutputPath>meshes\armor\tier3</OutputPath>
    <OutputFile GenWeights="true">Cuirass</OutputFile>
    <Shape target="Body">Body</Shape>
  </SliderSet>
</SliderSetInfo>)");

	auto loc = ProjectLocator::Locate(root.path / "Data");
	REQUIRE(loc.found);

	Catalog cat;
	REQUIRE(cat.Scan(loc));

	// First-wins on duplicate set name ("DupSet" from .osp beats .xml)
	const auto* dup = cat.FindSetByName("DupSet");
	REQUIRE(dup != nullptr);
	REQUIRE(dup->inputFile == "from_osp.nif");

	// Tier 5: first in scan order (*.osp before *.xml)
	cat.ResolveConflicts({}, "");
	REQUIRE(cat.FindWinnerByStem("meshes\\armor\\shared\\cuirass")->name == "SetFromOsp");
	// Tier 2: BuildSelection.xml <OutputChoice>
	REQUIRE(cat.FindWinnerByStem("meshes\\armor\\tier2\\cuirass")->name == "SetTier2");
	// Tier 3: BuildSelection.xml latest <Built>
	REQUIRE(cat.FindWinnerByStem("meshes\\armor\\tier3\\cuirass")->name == "SetTier3New");

	// Tier 4: armor made for the same body family as the installed body
	WriteTextFile(bsDir / "SliderSets" / "body.osp", R"(<?xml version="1.0" encoding="UTF-8"?>
<SliderSetInfo version="1">
  <SliderSet name="Body3BA">
    <DataFolder>Test</DataFolder>
    <SourceFile>test.nif</SourceFile>
    <OutputPath>meshes\actors\character\character assets</OutputPath>
    <OutputFile GenWeights="true">femalebody</OutputFile>
    <Shape target="Body">Body</Shape>
  </SliderSet>
</SliderSetInfo>)");
	WriteTextFile(bsDir / "SliderGroups" / "body.xml", R"(<?xml version="1.0" encoding="UTF-8"?>
<SliderGroups>
  <Group name="CBBE 3BA">
    <Member name="Body3BA"/>
  </Group>
</SliderGroups>)");
	REQUIRE(cat.Scan(loc));
	cat.ResolveConflicts({}, "");
	REQUIRE(cat.FindWinnerByStem("meshes\\armor\\shared\\cuirass")->name == "SetFromXmlAffinity");

	// Tier 1: INI [OutputChoice] overrides group affinity
	cat.ResolveConflicts({ { "meshes\\armor\\shared\\cuirass", "SetFromXml" } }, "");
	REQUIRE(cat.FindWinnerByStem("meshes\\armor\\shared\\cuirass")->name == "SetFromXml");

	// Without a body mesh to look at: BodySlide.xml <SelectedPreset>, if it is meant for that body
	REQUIRE(cat.ChoosePresetOfBody(kFemaleBodyStem, "", {}).name == "TestPreset");
}

TEST_CASE("Catalog resolves conflicts using MO2 mod priority and non-underwear filter", "[catalog]")
{
	TempDir root("mo2_catalog");
	const auto mo2Root = root.path / "MO2";
	const auto modLow = mo2Root / "mods" / "LowMod";
	const auto modHigh = mo2Root / "mods" / "HighMod";

	WriteTextFile(mo2Root / "ModOrganizer.ini", "[General]\nselected_profile=@ByteArray(test)\n");
	WriteTextFile(mo2Root / "profiles" / "test" / "modlist.txt",
		"# Generated\n+HighMod\n-DisabledMod\n+LowMod\n");

	// Use real temp MO2 mods directly via a virtual Data symlink or direct ProjectLocation?
	// Note: ProjectLocator points to one SliderSets dir, so we also test MO2 priority resolution
	// via Catalog::SetMo2PriorityOverridesForTesting AND test real MO2 file detection on HighMod.
	WriteTextFile(modHigh / "CalienteTools" / "BodySlide" / "SliderSets" / "z_high.osp", R"(<?xml version="1.0" encoding="UTF-8"?>
<SliderSetInfo version="1">
  <SliderSet name="HighBody Underwear">
    <DataFolder>High</DataFolder>
    <SourceFile>body.nif</SourceFile>
    <OutputPath>meshes\actors\character\character assets</OutputPath>
    <OutputFile GenWeights="true">femalebody</OutputFile>
    <Shape target="Body">Body</Shape>
  </SliderSet>
  <SliderSet name="HighBody Normal">
    <DataFolder>High</DataFolder>
    <SourceFile>body.nif</SourceFile>
    <OutputPath>meshes\actors\character\character assets</OutputPath>
    <OutputFile GenWeights="true">femalebody</OutputFile>
    <Shape target="Body">Body</Shape>
  </SliderSet>
</SliderSetInfo>)");

	WriteTextFile(modHigh / "CalienteTools" / "BodySlide" / "SliderSets" / "a_low.osp", R"(<?xml version="1.0" encoding="UTF-8"?>
<SliderSetInfo version="1">
  <SliderSet name="LowBody">
    <DataFolder>Low</DataFolder>
    <SourceFile>body.nif</SourceFile>
    <OutputPath>meshes\actors\character\character assets</OutputPath>
    <OutputFile GenWeights="true">femalebody</OutputFile>
    <Shape target="Body">Body</Shape>
  </SliderSet>
</SliderSetInfo>)");

	auto loc = ProjectLocator::Locate(modHigh);
	REQUIRE(loc.found);
	Catalog cat;
	REQUIRE(cat.Scan(loc));
	REQUIRE(cat.Mo2ProfileName() == "test");
	REQUIRE(cat.Mo2EnabledModCount() == 2);

	// Even though a_low.osp scanned before z_high.osp, give HighBody* rank 0 and LowBody rank 1
	cat.SetMo2PriorityOverridesForTesting({
		{ "LowBody", 1 },
		{ "HighBody Underwear", 0 },
		{ "HighBody Normal", 0 }
	});
	cat.ResolveConflicts({}, "");
	auto* winner = cat.FindWinnerByStem("meshes\\actors\\character\\character assets\\femalebody");
	REQUIRE(winner != nullptr);
	REQUIRE(winner->name == "HighBody Normal");

	// The variant the player already has goes before "Normal", but only among the sets of the winning mod
	cat.ResolveConflicts({}, "", { { kFemaleBodyStem, InstalledBody{ { "LowBody", "HighBody Underwear" } } } });
	REQUIRE(cat.FindWinnerByStem(kFemaleBodyStem)->name == "HighBody Underwear");
	cat.ResolveConflicts({}, "", { { kFemaleBodyStem, InstalledBody{ { "LowBody" } } } });
	REQUIRE(cat.FindWinnerByStem(kFemaleBodyStem)->name == "HighBody Normal");
}
