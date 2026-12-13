// SPDX-License-Identifier: GPL-3.0-or-later
#include "SyntheticFixtures.h"
#include "components/DiffData.h"
#include "core/PathUtil.h"

#include <bsa/tes4.hpp>

#include <atomic>
#include <chrono>
#include <fstream>

namespace AutoSlide::TestFixtures
{
	namespace
	{
		std::atomic<std::uint64_t> g_tempCounter{ 0 };
	}

	TempDir::TempDir(const std::string& prefix)
	{
		const auto id = g_tempCounter.fetch_add(1, std::memory_order_relaxed);
		const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
		path = std::filesystem::temp_directory_path() / ("autoslide_test_" + prefix + "_" + std::to_string(stamp) + "_" + std::to_string(id));
		std::filesystem::create_directories(path);
	}

	TempDir::~TempDir()
	{
		std::error_code ec;
		std::filesystem::remove_all(path, ec);
	}

	bool WriteTestNif(
		const std::filesystem::path& filePath,
		const std::vector<std::string>& shapeNames,
		bool sse,
		const std::string& bodyTriExtraData)
	{
		std::error_code ec;
		if (filePath.has_parent_path()) {
			std::filesystem::create_directories(filePath.parent_path(), ec);
		}

		nifly::NifFile nif;
		nifly::NiVersion ver(nifly::V20_2_0_7, 12, sse ? 100u : 83u);
		nif.Create(ver);

		std::vector<nifly::Vector3> verts = {
			{ 0.0f, 0.0f, 0.0f },
			{ 1.0f, 0.0f, 0.0f },
			{ 1.0f, 1.0f, 0.0f },
			{ 0.0f, 1.0f, 0.0f }
		};
		std::vector<nifly::Triangle> tris = {
			{ 0, 1, 2 },
			{ 0, 2, 3 }
		};
		std::vector<nifly::Vector2> uvs = {
			{ 0.0f, 0.0f },
			{ 1.0f, 0.0f },
			{ 1.0f, 1.0f },
			{ 0.0f, 1.0f }
		};

		nifly::NiShape* firstShape = nullptr;
		for (const auto& name : shapeNames) {
			auto* shape = nif.CreateShapeFromData(name, &verts, &tris, &uvs);
			if (!firstShape) {
				firstShape = shape;
			}
		}

		if (!bodyTriExtraData.empty() && firstShape) {
			auto extra = std::make_unique<nifly::NiStringExtraData>();
			extra->name.get() = "BODYTRI";
			extra->stringData.get() = bodyTriExtraData;
			nif.AssignExtraData(firstShape, std::move(extra));
		}

		std::ofstream out(filePath, std::ios::out | std::ios::binary | std::ios::trunc);
		if (!out.is_open()) {
			return false;
		}
		nifly::NifSaveOptions opts;
		opts.optimize = false;
		return nif.Save(out, opts) == 0;
	}

	bool WriteTestOsd(
		const std::filesystem::path& filePath,
		const std::unordered_map<std::string, std::unordered_map<std::uint16_t, nifly::Vector3>>& diffsByName)
	{
		std::error_code ec;
		if (filePath.has_parent_path()) {
			std::filesystem::create_directories(filePath.parent_path(), ec);
		}

		OSDataFile osd;
		for (const auto& [name, diffMap] : diffsByName) {
			osd.SetDataDiff(name, diffMap);
		}
		return osd.Write(PathUtil::PathToUtf8(filePath));
	}

	bool WriteTextFile(const std::filesystem::path& filePath, const std::string& content)
	{
		std::error_code ec;
		if (filePath.has_parent_path()) {
			std::filesystem::create_directories(filePath.parent_path(), ec);
		}
		std::ofstream out(filePath, std::ios::out | std::ios::binary | std::ios::trunc);
		if (!out.is_open()) {
			return false;
		}
		out.write(content.data(), static_cast<std::streamsize>(content.size()));
		return out.good();
	}

	bool WriteTestBsa(
		const std::filesystem::path& bsaPath,
		const std::unordered_map<std::string, std::vector<std::byte>>& files)
	{
		std::error_code ec;
		if (bsaPath.has_parent_path()) {
			std::filesystem::create_directories(bsaPath.parent_path(), ec);
		}

		bsa::tes4::archive ar;
		ar.archive_flags(
			bsa::tes4::archive_flag::directory_strings |
			bsa::tes4::archive_flag::file_strings);
		ar.archive_types(bsa::tes4::archive_type::meshes);

		for (const auto& [relPath, bytes] : files) {
			std::string norm = PathUtil::NormalizeDataRelPath(relPath);
			auto sep = norm.find_last_of('\\');
			std::string dirPart = (sep == std::string::npos) ? "." : norm.substr(0, sep);
			std::string filePart = (sep == std::string::npos) ? norm : norm.substr(sep + 1);

			bsa::tes4::file f;
			f.set_data(bytes);

			auto dirIt = ar.find(dirPart);
			if (dirIt == ar.end()) {
				bsa::tes4::directory d;
				d.insert(filePart, std::move(f));
				ar.insert(dirPart, std::move(d));
			} else {
				dirIt->second.insert(filePart, std::move(f));
			}
		}

		ar.write(bsaPath, bsa::tes4::version::sse);
		return std::filesystem::is_regular_file(bsaPath, ec);
	}

	std::string ReadBytes(const std::filesystem::path& p)
	{
		std::ifstream in(p, std::ios::in | std::ios::binary);
		if (!in.is_open()) {
			return {};
		}
		return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
	}

	bool WriteSkinnedArmorNif(
		const std::filesystem::path& filePath,
		const std::string& shapeName,
		const std::vector<nifly::Vector3>& verts,
		const std::vector<nifly::Triangle>& tris,
		const std::vector<std::string>& boneNames,
		const std::string& bodyTriVal)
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

		if (!bodyTriVal.empty()) {
			auto* root = nif.GetRootNode();
			if (root) {
				auto extra = std::make_unique<nifly::NiStringExtraData>();
				extra->name.get() = "BODYTRI";
				extra->stringData.get() = bodyTriVal;
				nif.AssignExtraData(root, std::move(extra));
			}
		}

		return nif.Save(PathUtil::PathToUtf8(filePath)) == 0;
	}

	std::string MakeOsp(
		const std::string& setName,
		const std::string& inputFile,
		const std::string& outPath,
		const std::string& outFile,
		const std::string& shapeName,
		const std::string& osdFile,
		const std::string& sliderName,
		const std::string& sliderTarget)
	{
		return
			"<SliderSetInfo version=\"1\">\n"
			"  <SliderSet name=\"" + setName + "\">\n"
			"    <DataFolder>Test</DataFolder>\n"
			"    <SourceFile>" + inputFile + "</SourceFile>\n"
			"    <OutputPath>" + outPath + "</OutputPath>\n"
			"    <OutputFile GenWeights=\"true\">" + outFile + "</OutputFile>\n"
			"    <Shape target=\"" + shapeName + "\">" + shapeName + "</Shape>\n"
			"    <Slider name=\"" + sliderName + "\" invert=\"false\" default=\"0\">\n"
			"      <Data name=\"" + sliderTarget + "\" target=\"" + shapeName + "\" local=\"true\">" + osdFile + "\\" + sliderTarget + "</Data>\n"
			"    </Slider>\n"
			"  </SliderSet>\n"
			"</SliderSetInfo>\n";
	}
}
