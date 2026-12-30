// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/Manifest.h"
#include "core/PathUtil.h"

#include <nlohmann/json.hpp>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>

#include <fstream>

namespace AutoSlide
{
	bool Manifest::Load(const std::filesystem::path& path)
	{
		Clear();

		std::error_code ec;
		if (!std::filesystem::is_regular_file(path, ec)) {
			return false;
		}

		std::ifstream in(path, std::ios::in | std::ios::binary);
		if (!in.is_open()) {
			return false;
		}

		try {
			nlohmann::json j;
			in >> j;
			if (!j.is_object() || !j.contains("entries") || !j["entries"].is_object()) {
				return false;
			}

			for (const auto& [stem, val] : j["entries"].items()) {
				if (!val.is_object()) {
					continue;
				}
				ManifestEntry entry;
				entry.setName = val.value("setName", "");
				entry.sourceOsp = val.value("sourceOsp", "");
				entry.fingerprint = val.value("fingerprint", "");
				entry.preset = val.value("preset", "");
				entry.builtAtUtc = val.value("builtAtUtc", "");
				entry.keptInstalled = val.value("keptInstalled", false);
				if (val.contains("outputs") && val["outputs"].is_array()) {
					for (const auto& o : val["outputs"]) {
						if (o.is_string()) {
							entry.outputs.push_back(o.get<std::string>());
						}
					}
				}
				if (val.contains("fileStamps") && val["fileStamps"].is_array()) {
					for (const auto& fs : val["fileStamps"]) {
						if (!fs.is_object()) {
							continue;
						}
						ManifestFileStamp stamp;
						stamp.relPath = PathUtil::NormalizeDataRelPath(fs.value("path", ""));
						stamp.fileSize = fs.value("size", std::uint64_t{ 0 });
						stamp.mtimeTicks = fs.value("mtime", std::int64_t{ 0 });
						if (!stamp.relPath.empty()) {
							entry.fileStamps.push_back(std::move(stamp));
						}
					}
				}
				entries_[PathUtil::NormalizeDataRelPath(stem)] = std::move(entry);
			}
			if (j.contains("failures") && j["failures"].is_object()) {
				for (const auto& [stem, val] : j["failures"].items()) {
					if (val.is_object()) {
						SetFailure(stem, ManifestFailure{ val.value("attempt", ""), val.value("reason", "") });
					}
				}
			}
			return true;
		} catch (...) {
			Clear();
			return false;
		}
	}

	bool Manifest::SaveAtomic(const std::filesystem::path& path) const
	{
		std::error_code ec;
		if (path.has_parent_path()) {
			std::filesystem::create_directories(path.parent_path(), ec);
			if (ec) {
				return false;
			}
		}

		nlohmann::json j;
		j["schemaVersion"] = 1;
		nlohmann::json entriesObj = nlohmann::json::object();
		for (const auto& [stem, entry] : entries_) {
			nlohmann::json stampsArr = nlohmann::json::array();
			for (const auto& st : entry.fileStamps) {
				stampsArr.push_back(nlohmann::json{
					{ "path", st.relPath },
					{ "size", st.fileSize },
					{ "mtime", st.mtimeTicks }
				});
			}
			nlohmann::json entryObj{
				{ "setName", entry.setName },
				{ "sourceOsp", entry.sourceOsp },
				{ "fingerprint", entry.fingerprint },
				{ "preset", entry.preset },
				{ "outputs", entry.outputs },
				{ "fileStamps", std::move(stampsArr) },
				{ "builtAtUtc", entry.builtAtUtc }
			};
			if (entry.keptInstalled) {
				entryObj["keptInstalled"] = true;
			}
			entriesObj[stem] = std::move(entryObj);
		}
		j["entries"] = std::move(entriesObj);
		if (!failures_.empty()) {
			nlohmann::json failuresObj = nlohmann::json::object();
			for (const auto& [stem, failure] : failures_) {
				failuresObj[stem] = nlohmann::json{ { "attempt", failure.attempt }, { "reason", failure.reason } };
			}
			j["failures"] = std::move(failuresObj);
		}

		// "replace": set names come from mods and are not always valid UTF-8, which would throw otherwise.
		const std::string text = j.dump(2, ' ', false, nlohmann::json::error_handler_t::replace);

		// Left alone when nothing changed: replacing the file gives it a new identity, which breaks a
		// mod manager's hardlink to it (Vortex then reports the manifest as changed after every session).
		if (std::filesystem::file_size(path, ec) == text.size() && !ec) {
			std::ifstream existing(path, std::ios::in | std::ios::binary);
			std::string current(text.size(), '\0');
			if (existing.read(current.data(), static_cast<std::streamsize>(current.size())) && current == text) {
				return true;
			}
		}
		ec.clear();

		auto tmpPath = path;
		tmpPath += L".autoslide.tmp";

		{
			std::ofstream out(tmpPath, std::ios::out | std::ios::binary | std::ios::trunc);
			if (!out.is_open()) {
				return false;
			}
			out << text;
			out.flush();
			if (!out.good()) {
				return false;
			}
		}

		if (!::MoveFileExW(
				tmpPath.c_str(),
				path.c_str(),
				MOVEFILE_REPLACE_EXISTING | MOVEFILE_COPY_ALLOWED | MOVEFILE_WRITE_THROUGH)) {
			std::filesystem::remove(tmpPath, ec);
			return false;
		}
		return true;
	}

	std::optional<ManifestEntry> Manifest::Find(const std::string& outputStem) const
	{
		auto it = entries_.find(PathUtil::NormalizeDataRelPath(outputStem));
		if (it == entries_.end()) {
			return std::nullopt;
		}
		return it->second;
	}

	void Manifest::Upsert(const std::string& outputStem, ManifestEntry entry)
	{
		const std::string stem = PathUtil::NormalizeDataRelPath(outputStem);
		failures_.erase(stem);
		entries_[stem] = std::move(entry);
	}

	void Manifest::SetFailure(const std::string& outputStem, ManifestFailure failure)
	{
		failures_[PathUtil::NormalizeDataRelPath(outputStem)] = std::move(failure);
	}

	const ManifestFailure* Manifest::FindFailure(const std::string& outputStem) const
	{
		const auto it = failures_.find(PathUtil::NormalizeDataRelPath(outputStem));
		return it == failures_.end() ? nullptr : &it->second;
	}

	bool Manifest::Remove(const std::string& outputStem)
	{
		return entries_.erase(PathUtil::NormalizeDataRelPath(outputStem)) > 0;
	}
}
