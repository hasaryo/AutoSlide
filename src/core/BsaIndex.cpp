// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/BsaIndex.h"
#include "core/PathUtil.h"

#include <bsa/tes4.hpp>

#include <algorithm>
#include <string>

namespace AutoSlide
{
	void BsaIndex::Build(const std::filesystem::path& dataDir)
	{
		Clear();

		std::error_code ec;
		if (!std::filesystem::is_directory(dataDir, ec)) {
			return;
		}

		std::vector<std::filesystem::path> bsaFiles;
		for (const auto& entry : std::filesystem::directory_iterator(dataDir, ec)) {
			if (ec) {
				break;
			}
			if (!entry.is_regular_file(ec)) {
				continue;
			}
			auto ext = PathUtil::ToLowerAscii(PathUtil::PathToUtf8(entry.path().extension()));
			if (ext == ".bsa") {
				bsaFiles.push_back(entry.path());
			}
		}

		std::sort(bsaFiles.begin(), bsaFiles.end());

		for (const auto& bsaPath : bsaFiles) {
			try {
				bsa::tes4::archive archive;
				archive.read(bsaPath);
				std::error_code statEc;
				const auto size = std::filesystem::file_size(bsaPath, statEc);
				const auto time = std::filesystem::last_write_time(bsaPath, statEc);
				const auto stamp = std::hash<std::string>{}(PathUtil::PathToUtf8(bsaPath.filename()) + '|' +
					std::to_string(size) + '|' + std::to_string(time.time_since_epoch().count()));

				for (const auto& [dirKey, dir] : archive) {
					const auto dirNumeric = dirKey.hash().numeric();
					for (const auto& [fileKey, file] : dir) {
						(void)file;
						auto& combined = entries_[BsaKey{ dirNumeric, fileKey.hash().numeric() }];
						combined = combined * 31 + stamp;
					}
				}

				++archiveCount_;
			} catch (const std::exception& e) {
				warnings_.push_back("Failed to index BSA '" + PathUtil::PathToUtf8(bsaPath.filename()) + "': " + e.what());
			} catch (...) {
				warnings_.push_back("Failed to index BSA '" + PathUtil::PathToUtf8(bsaPath.filename()) + "': unknown error");
			}
		}
	}

	bool BsaIndex::Contains(std::string_view relPath) const
	{
		return Find(relPath) != entries_.end();
	}

	std::uint64_t BsaIndex::ArchiveStamp(std::string_view relPath) const
	{
		const auto it = Find(relPath);
		return it == entries_.end() ? 0 : it->second;
	}

	BsaIndex::Entries::const_iterator BsaIndex::Find(std::string_view relPath) const
	{
		if (entries_.empty() || relPath.empty()) {
			return entries_.end();
		}

		std::string norm = PathUtil::NormalizeDataRelPath(relPath);
		if (norm.empty()) {
			return entries_.end();
		}

		const auto sep = norm.find_last_of('\\');
		std::string_view dirPart;
		std::string_view filePart;
		if (sep == std::string::npos) {
			dirPart = ".";
			filePart = norm;
		} else {
			dirPart = std::string_view(norm).substr(0, sep);
			filePart = std::string_view(norm).substr(sep + 1);
		}

		const auto dirHash = bsa::tes4::hashing::hash_directory(dirPart).numeric();
		const auto fileHash = bsa::tes4::hashing::hash_file(filePart).numeric();
		return entries_.find(BsaKey{ dirHash, fileHash });
	}
}
