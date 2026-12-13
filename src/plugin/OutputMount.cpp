// SPDX-License-Identifier: GPL-3.0-or-later
#include "OutputMount.h"
#include "core/PathUtil.h"
#include "core/Writer.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>

#include <array>
#include <cstdint>
#include <fstream>
#include <sstream>
#include <string>
#include <utility>

namespace AutoSlide::OutputMount
{
	namespace
	{
		bool g_mounted = false;
		bool g_mountAttempted = false;
		bool g_overrideVerified = false;
		bool g_registeredHigh = false;
		bool g_registeredLow = false;
		std::string g_workingPrefix;

		std::wstring StripVerbatimPrefix(std::wstring w)
		{
			if (w.rfind(L"\\\\?\\UNC\\", 0) == 0) {
				return L"\\\\" + w.substr(8);
			}
			if (w.rfind(L"\\\\?\\", 0) == 0) {
				return w.substr(4);
			}
			return w;
		}

		std::string WideStringToAnsi(const std::wstring& w, bool& usedDefaultChar)
		{
			usedDefaultChar = false;
			if (w.empty()) {
				return {};
			}
			BOOL anyDefault = FALSE;
			const int needed = ::WideCharToMultiByte(
				CP_ACP,
				WC_NO_BEST_FIT_CHARS,
				w.c_str(),
				static_cast<int>(w.size()),
				nullptr,
				0,
				nullptr,
				&anyDefault);
			if (needed <= 0) {
				return {};
			}
			std::string out(static_cast<std::size_t>(needed), '\0');
			anyDefault = FALSE;
			const int written = ::WideCharToMultiByte(
				CP_ACP,
				WC_NO_BEST_FIT_CHARS,
				w.c_str(),
				static_cast<int>(w.size()),
				out.data(),
				needed,
				nullptr,
				&anyDefault);
			if (written <= 0) {
				return {};
			}
			usedDefaultChar = (anyDefault != FALSE);
			return out;
		}

		struct PrefixPair
		{
			std::string withSlash;
			std::string noSlash;
		};

		PrefixPair BuildAnsiPrefixes(const std::filesystem::path& dir)
		{
			PrefixPair pair;
			std::error_code ec;
			std::wstring absW = StripVerbatimPrefix(std::filesystem::absolute(dir, ec).native());
			if (absW.empty()) {
				return pair;
			}

			bool usedDefault = false;
			std::string ansi = WideStringToAnsi(absW, usedDefault);
			if (ansi.empty() || usedDefault) {
				DWORD shortLen = ::GetShortPathNameW(absW.c_str(), nullptr, 0);
				if (shortLen > 0) {
					std::wstring shortW(shortLen, L'\0');
					DWORD got = ::GetShortPathNameW(absW.c_str(), shortW.data(), shortLen);
					if (got > 0 && got < shortLen) {
						shortW.resize(got);
						bool dummyDefault = false;
						std::string shortAnsi = WideStringToAnsi(shortW, dummyDefault);
						if (!shortAnsi.empty()) {
							ansi = std::move(shortAnsi);
						}
					}
				}
			}

			for (char& ch : ansi) {
				if (ch == '/') {
					ch = '\\';
				}
			}
			while (!ansi.empty() && ansi.back() == '\\') {
				ansi.pop_back();
			}
			if (ansi.empty()) {
				return pair;
			}

			pair.noSlash = ansi;
			pair.withSlash = ansi + '\\';
			if (pair.withSlash.size() >= 200) {
				logs::warn("OutputMount: output path '{}' is {} chars (close to Skyrim's 260-char MAX_PATH limit)",
					pair.withSlash, pair.withSlash.size());
			}
			return pair;
		}

		bool TryMountWithPrefix(
			const std::string& prefix,
			std::uint32_t priority,
			std::string& outResolvedName)
		{
			outResolvedName.clear();
			auto* loc = RE::BSResource::LooseFileLocation::Create(prefix.c_str());
			if (!loc) {
				return false;
			}
			RE::BSResource::RegisterLocation(loc, priority);

			RE::BSResourceNiBinaryStream s("SKSE\\Plugins\\AutoSlide\\.mount_probe");
			if (!s.good() || !s.stream) {
				return false;
			}

			RE::BSFixedString name;
			if (s.stream->DoGetName(name) && name.c_str()) {
				outResolvedName = name.c_str();
			}

			std::array<char, 32> buf{};
			std::uint64_t readBytes = 0;
			(void)s.stream->DoRead(buf.data(), buf.size(), readBytes);
			if (readBytes == 0) {
				return false;
			}

			const std::string_view content(buf.data(), static_cast<std::size_t>(readBytes));
			return content.rfind("AutoSlideMountProbe", 0) == 0;
		}

		bool StreamMatchesFingerprint(
			const std::string& relPath,
			const std::string& expectedFp,
			std::string& outResolvedName)
		{
			outResolvedName.clear();
			const std::string normPath = PathUtil::NormalizeMeshRelPath(relPath);
			if (normPath.empty()) {
				return false;
			}

			RE::BSResourceNiBinaryStream s(normPath.c_str());
			if (!s.good() || !s.stream) {
				return false;
			}

			RE::BSFixedString name;
			if (s.stream->DoGetName(name) && name.c_str()) {
				outResolvedName = name.c_str();
			}

			constexpr std::uint64_t kMaxBytes = 64ULL * 1024ULL * 1024ULL;
			constexpr std::uint64_t kChunkBytes = 64ULL * 1024ULL;
			std::string buffer;
			std::array<char, kChunkBytes> chunk{};
			while (buffer.size() < kMaxBytes) {
				std::uint64_t readBytes = 0;
				const auto err = s.stream->DoRead(chunk.data(), chunk.size(), readBytes);
				if (readBytes > 0) {
					buffer.append(chunk.data(), static_cast<std::size_t>(readBytes));
				}
				if (err != RE::BSResource::ErrorCode::kNone || readBytes == 0) {
					break;
				}
			}

			if (buffer.empty()) {
				return false;
			}

			std::istringstream iss(buffer, std::ios::in | std::ios::binary);
			const NifQuickMeta meta = Writer::InspectNifStream(iss, true, false);
			return meta.valid && meta.hasAutoSlideMarker && meta.autoSlideFingerprint == expectedFp;
		}
	}

	bool EnsureMounted(const std::filesystem::path& outputDir)
	{
		if (g_mounted) {
			return true;
		}
		if (g_mountAttempted) {
			return false;
		}
		g_mountAttempted = true;

		const auto prefixes = BuildAnsiPrefixes(outputDir);
		if (prefixes.withSlash.empty()) {
			logs::warn("OutputMount: could not resolve ANSI path for '{}'", PathUtil::PathToUtf8(outputDir));
			return false;
		}

		const std::filesystem::path probeDir = outputDir / "SKSE" / "Plugins" / "AutoSlide";
		const std::filesystem::path probeDisk = probeDir / ".mount_probe";
		std::error_code ec;
		std::filesystem::create_directories(probeDir, ec);
		{
			std::ofstream out(probeDisk, std::ios::out | std::ios::binary | std::ios::trunc);
			if (!out.is_open()) {
				logs::warn("OutputMount: failed to write probe file '{}'", PathUtil::PathToUtf8(probeDisk));
				return false;
			}
			out << "AutoSlideMountProbe\n";
			out.flush();
		}

		struct ProbeCleanup
		{
			std::filesystem::path path;
			~ProbeCleanup()
			{
				std::error_code rmEc;
				std::filesystem::remove(path, rmEc);
			}
		} cleanup{ probeDisk };

		const std::array<std::pair<std::string, std::uint32_t>, 4> attempts = { {
			{ prefixes.withSlash, 0xFFFFFFFFu },
			{ prefixes.noSlash, 0xFFFFFFFFu },
			{ prefixes.withSlash, 0u },
			{ prefixes.noSlash, 0u }
		} };

		for (const auto& [prefix, prio] : attempts) {
			std::string resolvedName;
			if (TryMountWithPrefix(prefix, prio, resolvedName)) {
				g_mounted = true;
				g_workingPrefix = prefix;
				g_registeredHigh = (prio == 0xFFFFFFFFu);
				g_registeredLow = (prio == 0u);
				logs::info(
					"OutputMount: mounted '{}' in BSResource (prefix='{}', priority=0x{:08X}, probe='{}')",
					PathUtil::PathToUtf8(outputDir),
					g_workingPrefix,
					prio,
					resolvedName);
				return true;
			}
		}

		logs::warn(
			"OutputMount: could not verify live BSResource mount for '{}'; outputs were written directly there and will load automatically on next launch",
			PathUtil::PathToUtf8(outputDir));
		return false;
	}

	void VerifyOverridesData(
		const std::string& sampleRelNifPath,
		const std::string& expectedFingerprint)
	{
		if (!g_mounted || g_overrideVerified || sampleRelNifPath.empty() || expectedFingerprint.empty()) {
			return;
		}

		std::string resolvedName;
		if (StreamMatchesFingerprint(sampleRelNifPath, expectedFingerprint, resolvedName)) {
			g_overrideVerified = true;
			logs::info(
				"OutputMount: verified BSResource resolves '{}' from output mod ('{}') over Data\\",
				sampleRelNifPath,
				resolvedName);
			return;
		}

		if (!g_registeredLow && !g_workingPrefix.empty()) {
			auto* locLow = RE::BSResource::LooseFileLocation::Create(g_workingPrefix.c_str());
			if (locLow) {
				RE::BSResource::RegisterLocation(locLow, 0u);
			}
			g_registeredLow = true;

			std::string resolvedName2;
			if (StreamMatchesFingerprint(sampleRelNifPath, expectedFingerprint, resolvedName2)) {
				g_overrideVerified = true;
				logs::info(
					"OutputMount: verified BSResource overrides Data\\ at priority 0 ('{}' -> '{}')",
					sampleRelNifPath,
					resolvedName2);
				return;
			}
		}

		g_overrideVerified = true;
		logs::warn(
			"OutputMount: BSResource resolved '{}' to '{}' instead of output mod (Launch #1 override over existing loose Data\\ files not active; restart Skyrim once so MO2 mounts the output mod)",
			sampleRelNifPath,
			resolvedName);
	}

	bool IsMounted() noexcept
	{
		return g_mounted;
	}

	bool IsOverrideVerified() noexcept
	{
		return g_overrideVerified;
	}
}
