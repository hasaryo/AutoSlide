// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <filesystem>
#include <string>
#include <string_view>

namespace AutoSlide::PathUtil
{
	std::wstring Utf8ToWide(std::string_view utf8);
	std::string WideToUtf8(std::wstring_view wide);
	std::filesystem::path Utf8Path(std::string_view utf8);
	std::string PathToUtf8(const std::filesystem::path& path);

	std::string ToLowerAscii(std::string_view sv);
	bool EqualsInsens(std::string_view a, std::string_view b);

	// Replaces '/' with '\', collapses consecutive '\', trims leading/trailing '\'.
	std::string NormalizeSlashes(std::string_view path);

	// Normalizes a Skyrim relative path under Data\ (lowercase, single '\', strips leading "data\").
	std::string NormalizeDataRelPath(std::string_view path);

	// Normalizes a mesh path relative to Data\ (ensures "meshes\" prefix if not already starting with "meshes\").
	std::string NormalizeMeshRelPath(std::string_view path);

	// Normalizes a mesh path and strips "_0.nif", "_1.nif", or ".nif" suffix.
	std::string ExtractMeshStem(std::string_view relNifPath);

	// Case-insensitive glob matching supporting '*' and '?'.
	bool GlobMatchInsens(std::string_view pattern, std::string_view text);

	// A folder written in AutoSlide.ini, with or without quotes. Under Wine or Proton it may also be a
	// Linux path such as /home/name/mods.
	std::filesystem::path PathFromSetting(std::string_view setting);
}
