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

				for (const auto& [dirKey, dir] : archive) {
					const auto dirNumeric = dirKey.hash().numeric();
					for (const auto& [fileKey, file] : dir) {
						(void)file;
						entries_.insert(BsaKey{ dirNumeric, fileKey.hash().numeric() });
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
		if (entries_.empty() || relPath.empty()) {
			return false;
		}

		std::string norm = PathUtil::NormalizeDataRelPath(relPath);
		if (norm.empty()) {
			return false;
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
		return entries_.contains(BsaKey{ dirHash, fileHash });
	}
}
