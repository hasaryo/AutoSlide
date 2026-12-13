// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

namespace AutoSlide
{
	struct ManifestFileStamp
	{
		std::string relPath;
		std::uint64_t fileSize = 0;
		std::int64_t mtimeTicks = 0;
	};

	struct ManifestEntry
	{
		std::string setName;
		std::string sourceOsp;
		std::string fingerprint;
		std::string preset;
		std::vector<std::string> outputs;
		std::string builtAtUtc;
		std::vector<ManifestFileStamp> fileStamps;
		// True when the installed mesh was good enough and nothing was written.
		// fileStamps then describe the installed files under Data\, not AutoSlide outputs.
		bool keptInstalled = false;
	};

	class Manifest
	{
	public:
		bool Load(const std::filesystem::path& path);
		bool SaveAtomic(const std::filesystem::path& path) const;

		std::optional<ManifestEntry> Find(const std::string& outputStem) const;
		void Upsert(const std::string& outputStem, ManifestEntry entry);
		bool Remove(const std::string& outputStem);

		const std::unordered_map<std::string, ManifestEntry>& Entries() const noexcept { return entries_; }
		void Clear() noexcept { entries_.clear(); }

	private:
		std::unordered_map<std::string, ManifestEntry> entries_;
	};
}
