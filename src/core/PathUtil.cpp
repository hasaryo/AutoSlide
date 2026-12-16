// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/PathUtil.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>

#include <algorithm>
#include <cctype>

namespace AutoSlide::PathUtil
{
	std::wstring Utf8ToWide(std::string_view utf8)
	{
		if (utf8.empty()) {
			return {};
		}
		int needed = ::MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), nullptr, 0);
		if (needed <= 0) {
			return {};
		}
		std::wstring wide(static_cast<size_t>(needed), L'\0');
		::MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), wide.data(), needed);
		return wide;
	}

	std::string WideToUtf8(std::wstring_view wide)
	{
		if (wide.empty()) {
			return {};
		}
		int needed = ::WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()), nullptr, 0, nullptr, nullptr);
		if (needed <= 0) {
			return {};
		}
		std::string utf8(static_cast<size_t>(needed), '\0');
		::WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()), utf8.data(), needed, nullptr, nullptr);
		return utf8;
	}

	std::filesystem::path Utf8Path(std::string_view utf8)
	{
		return std::filesystem::path(Utf8ToWide(utf8));
	}

	std::string PathToUtf8(const std::filesystem::path& path)
	{
		return WideToUtf8(path.native());
	}

	std::string ToLowerAscii(std::string_view sv)
	{
		std::string out(sv);
		for (char& ch : out) {
			ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
		}
		return out;
	}

	bool EqualsInsens(std::string_view a, std::string_view b)
	{
		if (a.size() != b.size()) {
			return false;
		}
		for (size_t i = 0; i < a.size(); ++i) {
			if (std::tolower(static_cast<unsigned char>(a[i])) !=
				std::tolower(static_cast<unsigned char>(b[i]))) {
				return false;
			}
		}
		return true;
	}

	std::string NormalizeSlashes(std::string_view path)
	{
		std::string out;
		out.reserve(path.size());
		bool prevSlash = false;
		for (char ch : path) {
			if (ch == '/' || ch == '\\') {
				if (!out.empty() && !prevSlash) {
					out.push_back('\\');
				}
				prevSlash = true;
			} else {
				out.push_back(ch);
				prevSlash = false;
			}
		}
		while (!out.empty() && out.back() == '\\') {
			out.pop_back();
		}
		return out;
	}

	std::string NormalizeDataRelPath(std::string_view path)
	{
		std::string norm = ToLowerAscii(NormalizeSlashes(path));
		if (norm.rfind("data\\", 0) == 0) {
			norm.erase(0, 5);
		}
		return norm;
	}

	std::string NormalizeMeshRelPath(std::string_view path)
	{
		std::string norm = NormalizeDataRelPath(path);
		if (norm.empty()) {
			return norm;
		}
		if (norm.rfind("meshes\\", 0) != 0) {
			norm.insert(0, "meshes\\");
		}
		return norm;
	}

	std::string ExtractMeshStem(std::string_view relNifPath)
	{
		std::string norm = NormalizeMeshRelPath(relNifPath);
		auto stripSuffix = [&](std::string_view suffix) {
			if (norm.size() >= suffix.size() &&
				norm.compare(norm.size() - suffix.size(), suffix.size(), suffix) == 0) {
				norm.resize(norm.size() - suffix.size());
				return true;
			}
			return false;
		};
		if (!stripSuffix("_0.nif") && !stripSuffix("_1.nif")) {
			stripSuffix(".nif");
		}
		return norm;
	}

	bool GlobMatchInsens(std::string_view pattern, std::string_view text)
	{
		std::string normPat = NormalizeSlashes(pattern);
		std::string normTxt = NormalizeSlashes(text);

		size_t p = 0;
		size_t t = 0;
		size_t starIdx = std::string::npos;
		size_t matchIdx = 0;

		while (t < normTxt.size()) {
			if (p < normPat.size() && (normPat[p] == '?' ||
					std::tolower(static_cast<unsigned char>(normPat[p])) ==
						std::tolower(static_cast<unsigned char>(normTxt[t])))) {
				++p;
				++t;
			} else if (p < normPat.size() && normPat[p] == '*') {
				starIdx = p++;
				matchIdx = t;
			} else if (starIdx != std::string::npos) {
				p = starIdx + 1;
				t = ++matchIdx;
			} else {
				return false;
			}
		}

		while (p < normPat.size() && normPat[p] == '*') {
			++p;
		}
		return p == normPat.size();
	}

	std::filesystem::path PathFromSetting(std::string_view setting)
	{
		std::string value(setting);
		if (value.size() >= 2 && value.front() == '"' && value.back() == '"') {
			value = value.substr(1, value.size() - 2);
		}
		if (!value.starts_with('/') || value.starts_with("//")) {
			return Utf8Path(value);
		}
		// Wine converts Linux paths itself.
		using WineGetDosFileName = WCHAR*(CDECL*)(LPCSTR);
		if (const auto toDos = reinterpret_cast<WineGetDosFileName>(
				::GetProcAddress(::GetModuleHandleW(L"kernel32.dll"), "wine_get_dos_file_name"))) {
			if (WCHAR* dos = toDos(value.c_str())) {
				std::filesystem::path path(dos);
				::HeapFree(::GetProcessHeap(), 0, dos);
				return path;
			}
		}
		// Wine shows the Linux root as drive Z: unless it was changed.
		std::ranges::replace(value, '/', '\\');
		return Utf8Path("Z:" + value);
	}
}
