// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <NifFile.hpp>

#include <filesystem>
#include <string>
#include <unordered_map>
#include <vector>

namespace AutoSlide::TestFixtures
{
	struct TempDir
	{
		std::filesystem::path path;
		explicit TempDir(const std::string& prefix);
		~TempDir();
	};

	// Creates a minimal SSE (or LE if sse=false) NIF with a quad (4 verts, 2 tris, UVs).
	// Optionally adds a second shape if shapeNames.size() > 1.
	bool WriteTestNif(
		const std::filesystem::path& filePath,
		const std::vector<std::string>& shapeNames = { "BodyShape" },
		bool sse = true,
		const std::string& bodyTriExtraData = "");

	// Writes an .osd file with named TargetDataDiffs blocks.
	bool WriteTestOsd(
		const std::filesystem::path& filePath,
		const std::unordered_map<std::string, std::unordered_map<std::uint16_t, nifly::Vector3>>& diffsByName);

	// Writes a UTF-8 text file (e.g. .osp, .xml, .ini).
	bool WriteTextFile(const std::filesystem::path& filePath, const std::string& content);

	// Writes a minimal SSE .bsa archive containing the given relative paths -> byte contents.
	bool WriteTestBsa(
		const std::filesystem::path& bsaPath,
		const std::unordered_map<std::string, std::vector<std::byte>>& files);

	std::string ReadBytes(const std::filesystem::path& p);

	// Writes an SSE NIF with one skinned shape, optionally with BODYTRI on its root.
	bool WriteSkinnedArmorNif(
		const std::filesystem::path& filePath,
		const std::string& shapeName,
		const std::vector<nifly::Vector3>& verts,
		const std::vector<nifly::Triangle>& tris,
		const std::vector<std::string>& boneNames,
		const std::string& bodyTriVal = "");

	// An .osp with a single GenWeights set that has one shape and one slider.
	std::string MakeOsp(
		const std::string& setName,
		const std::string& inputFile,
		const std::string& outPath,
		const std::string& outFile,
		const std::string& shapeName,
		const std::string& osdFile,
		const std::string& sliderName,
		const std::string& sliderTarget);
}
