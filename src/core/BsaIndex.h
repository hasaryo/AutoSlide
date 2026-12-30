// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace AutoSlide
{
	struct BsaKey
	{
		std::uint64_t dirHash = 0;
		std::uint64_t fileHash = 0;

		bool operator==(const BsaKey& other) const noexcept
		{
			return dirHash == other.dirHash && fileHash == other.fileHash;
		}
	};

	struct BsaKeyHash
	{
		std::size_t operator()(const BsaKey& k) const noexcept
		{
			std::size_t h1 = std::hash<std::uint64_t>{}(k.dirHash);
			std::size_t h2 = std::hash<std::uint64_t>{}(k.fileHash);
			return h1 ^ (h2 + 0x9e3779b97f4a7c15ULL + (h1 << 6) + (h1 >> 2));
		}
	};

	class BsaIndex
	{
	public:
		// Scans all *.bsa files in dataDir using refs/bsa, indexing directory+file hashes
		// and releasing all file/mmio handles immediately after each archive.
		void Build(const std::filesystem::path& dataDir);

		// Fast negative check: returns true if any indexed BSA contains relPath (e.g. "meshes\\armor\\cuirass_0.nif").
		bool Contains(std::string_view relPath) const;

		// Changes when an archive with this file is added, removed or replaced. 0 = in no archive.
		std::uint64_t ArchiveStamp(std::string_view relPath) const;

		std::size_t ArchiveCount() const noexcept { return archiveCount_; }
		std::size_t EntryCount() const noexcept { return entries_.size(); }
		const std::vector<std::string>& Warnings() const noexcept { return warnings_; }

		void Clear() noexcept
		{
			entries_.clear();
			warnings_.clear();
			archiveCount_ = 0;
		}

	private:
		using Entries = std::unordered_map<BsaKey, std::uint64_t, BsaKeyHash>;  // -> ArchiveStamp
		Entries::const_iterator Find(std::string_view relPath) const;

		Entries entries_;
		std::vector<std::string> warnings_;
		std::size_t archiveCount_ = 0;
	};
}
