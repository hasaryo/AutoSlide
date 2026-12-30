// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/Catalog.h"
#include "core/PathUtil.h"

#include "components/SliderSet.h"
#include "wxshim.h"

#include <tinyxml2.h>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <fstream>
#include <iterator>
#include <optional>
#include <sstream>
#include <unordered_set>

namespace AutoSlide
{
	namespace
	{
		std::string ReadSelectedPresetFromBodySlideXml(const std::filesystem::path& bodySlideXml)
		{
			std::error_code ec;
			if (bodySlideXml.empty() || !std::filesystem::is_regular_file(bodySlideXml, ec)) {
				return {};
			}

			FILE* fp = nullptr;
			if (_wfopen_s(&fp, bodySlideXml.c_str(), L"rb") != 0 || !fp) {
				return {};
			}

			tinyxml2::XMLDocument doc;
			const auto err = doc.LoadFile(fp);
			fclose(fp);
			if (err != tinyxml2::XML_SUCCESS) {
				return {};
			}

			auto* root = doc.FirstChildElement("BodySlideConfig");
			if (!root) {
				return {};
			}
			auto* sel = root->FirstChildElement("SelectedPreset");
			if (!sel || !sel->GetText()) {
				return {};
			}
			return sel->GetText();
		}

		std::string TrimAscii(std::string_view sv)
		{
			constexpr std::string_view ws = " \t\r\n";
			const auto first = sv.find_first_not_of(ws);
			if (first == std::string_view::npos) {
				return {};
			}
			const auto last = sv.find_last_not_of(ws);
			return std::string(sv.substr(first, last - first + 1));
		}

		std::filesystem::path ResolveRealPath(const std::filesystem::path& p)
		{
			HANDLE h = ::CreateFileW(
				p.c_str(),
				GENERIC_READ,
				FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
				nullptr,
				OPEN_EXISTING,
				FILE_ATTRIBUTE_NORMAL,
				nullptr);
			if (h == INVALID_HANDLE_VALUE) {
				return p;
			}

			std::wstring buf(512, L'\0');
			DWORD len = ::GetFinalPathNameByHandleW(h, buf.data(), static_cast<DWORD>(buf.size()), FILE_NAME_NORMALIZED | VOLUME_NAME_DOS);
			if (len >= buf.size()) {
				buf.resize(len + 1);
				len = ::GetFinalPathNameByHandleW(h, buf.data(), static_cast<DWORD>(buf.size()), FILE_NAME_NORMALIZED | VOLUME_NAME_DOS);
			}
			::CloseHandle(h);

			if (len == 0 || len >= buf.size()) {
				return p;
			}
			buf.resize(len);
			if (buf.rfind(L"\\\\?\\UNC\\", 0) == 0) {
				buf = L"\\\\" + buf.substr(8);
			} else if (buf.rfind(L"\\\\?\\", 0) == 0) {
				buf = buf.substr(4);
			}
			return std::filesystem::path(buf);
		}

		// Undoes the escaping Qt applies to INI values: "...", @ByteArray(...), \\ and \xNN.
		std::string DecodeQtValue(std::string_view raw)
		{
			std::string val = TrimAscii(raw);
			if (val.size() >= 2 && val.front() == '"' && val.back() == '"') {
				val = val.substr(1, val.size() - 2);
			}
			bool isUtf8Bytes = false;
			if (val.starts_with("@ByteArray(") && val.ends_with(')')) {
				val = val.substr(11, val.size() - 12);
				isUtf8Bytes = true;
			}

			std::string out;
			for (std::size_t i = 0; i < val.size(); ++i) {
				if (val[i] != '\\' || i + 1 >= val.size()) {
					out += val[i];
					continue;
				}
				if (val[i + 1] == '\\' || val[i + 1] == '"') {
					out += val[++i];
					continue;
				}
				unsigned int code = 0;
				std::size_t end = i + 2;
				while (val[i + 1] == 'x' && end < val.size() && std::isxdigit(static_cast<unsigned char>(val[end]))) {
					code = code * 16 + static_cast<unsigned int>(std::stoi(std::string(1, val[end]), nullptr, 16));
					++end;
				}
				if (end == i + 2) {
					out += val[i];
					continue;
				}
				if (isUtf8Bytes) {
					out += static_cast<char>(code);
				} else {
					out += PathUtil::WideToUtf8(std::wstring(1, static_cast<wchar_t>(code)));
				}
				i = end - 1;
			}
			return TrimAscii(out);
		}

		struct Mo2InstanceData
		{
			std::filesystem::path root;  // folder holding ModOrganizer.ini
			std::string profileName;
			std::filesystem::path modsDir;
			std::filesystem::path overwriteDir;
			std::filesystem::path profilesDir;
			std::unordered_map<std::string, std::size_t> enabledRanks;
			std::unordered_map<std::string, std::string> enabledExactNames;
			std::unordered_set<std::string> disabledMods;
		};

		std::filesystem::path ResolveMo2ConfiguredDir(
			const std::string& rawSetting,
			const std::filesystem::path& baseDir,
			const std::filesystem::path& defaultDir)
		{
			if (rawSetting.empty()) {
				return defaultDir;
			}
			const std::string baseUtf8 = PathUtil::PathToUtf8(baseDir);
			std::string resolved = rawSetting;
			const std::string token = "%BASE_DIR%";
			for (;;) {
				const auto pos = resolved.find(token);
				if (pos == std::string::npos) {
					break;
				}
				resolved.replace(pos, token.size(), baseUtf8);
			}
			std::filesystem::path p = PathUtil::Utf8Path(resolved);
			if (p.is_relative()) {
				p = baseDir / p;
			}
			return p.lexically_normal();
		}

		// Reads the profile name and folders from <root>\ModOrganizer.ini.
		bool ReadMo2Directories(const std::filesystem::path& root, Mo2InstanceData& outData)
		{
			outData = Mo2InstanceData{};

			std::ifstream iniFile(root / "ModOrganizer.ini");
			if (!iniFile.is_open()) {
				return false;
			}

			std::unordered_map<std::string, std::string> values;
			std::string section;
			std::string line;
			while (std::getline(iniFile, line)) {
				if (line.starts_with("\xEF\xBB\xBF")) {
					line.erase(0, 3);
				}
				const std::string trimmed = TrimAscii(line);
				if (trimmed.empty() || trimmed[0] == ';' || trimmed[0] == '#') {
					continue;
				}
				if (trimmed.front() == '[' && trimmed.back() == ']') {
					section = PathUtil::ToLowerAscii(TrimAscii(std::string_view(trimmed).substr(1, trimmed.size() - 2)));
					continue;
				}
				const auto eq = trimmed.find('=');
				if (eq == std::string::npos) {
					continue;
				}
				const std::string key = PathUtil::ToLowerAscii(TrimAscii(std::string_view(trimmed).substr(0, eq)));
				values[section + "/" + key] = DecodeQtValue(std::string_view(trimmed).substr(eq + 1));
			}

			outData.root = root;
			outData.profileName = values["general/selected_profile"];
			const std::filesystem::path baseDir = ResolveMo2ConfiguredDir(values["settings/base_directory"], root, root);
			outData.modsDir = ResolveMo2ConfiguredDir(values["settings/mod_directory"], baseDir, baseDir / "mods");
			outData.overwriteDir = ResolveMo2ConfiguredDir(values["settings/overwrite_directory"], baseDir, baseDir / "overwrite");
			outData.profilesDir = ResolveMo2ConfiguredDir(values["settings/profiles_directory"], baseDir, baseDir / "profiles");
			return !outData.profileName.empty();
		}

		// First path component of file below dir; empty when file is not inside dir.
		std::optional<std::string> FirstComponentBelow(const std::filesystem::path& dir, const std::filesystem::path& file)
		{
			const std::string dirNorm = PathUtil::ToLowerAscii(PathUtil::NormalizeSlashes(PathUtil::PathToUtf8(dir))) + "\\";
			const std::string fileNorm = PathUtil::NormalizeSlashes(PathUtil::PathToUtf8(file));
			if (dirNorm.size() < 2 || !PathUtil::ToLowerAscii(fileNorm).starts_with(dirNorm)) {
				return std::nullopt;
			}
			const std::string rest = fileNorm.substr(dirNorm.size());
			return rest.substr(0, rest.find('\\'));
		}

		bool IsInsideInstance(const Mo2InstanceData& data, const std::filesystem::path& realFilePath)
		{
			return FirstComponentBelow(data.modsDir, realFilePath) || FirstComponentBelow(data.overwriteDir, realFilePath);
		}

		// Finds the Mod Organizer 2 instance a file comes from.
		bool FindMo2Instance(const std::filesystem::path& realFilePath, Mo2InstanceData& outData)
		{
			std::vector<std::filesystem::path> candidates;

			// ModOrganizer.ini in one of the parent folders (the usual layout).
			for (auto dir = realFilePath.parent_path(); dir.has_relative_path(); dir = dir.parent_path()) {
				candidates.push_back(dir);
			}

			// Portable instance with its mods elsewhere: the INI sits next to the DLL MO2 injected into the game.
			if (const HMODULE usvfs = ::GetModuleHandleW(L"usvfs_x64.dll")) {
				std::wstring buf(1024, L'\0');
				buf.resize(::GetModuleFileNameW(usvfs, buf.data(), static_cast<DWORD>(buf.size())));
				candidates.push_back(std::filesystem::path(buf).parent_path());
			}

			// Global instances, which usually keep their mods in another folder or on another drive.
			std::wstring localAppData(1024, L'\0');
			localAppData.resize(::GetEnvironmentVariableW(L"LOCALAPPDATA", localAppData.data(), static_cast<DWORD>(localAppData.size())));
			std::error_code ec;
			if (!localAppData.empty()) {
				for (const auto& entry : std::filesystem::directory_iterator(std::filesystem::path(localAppData) / "ModOrganizer", ec)) {
					candidates.push_back(entry.path());
				}
			}

			for (const auto& root : candidates) {
				if (std::filesystem::is_regular_file(root / "ModOrganizer.ini", ec) &&
					ReadMo2Directories(root, outData) &&
					IsInsideInstance(outData, realFilePath)) {
					return true;
				}
			}
			outData = Mo2InstanceData{};
			return false;
		}

		bool ReadMo2Modlist(Mo2InstanceData& outData)
		{
			std::ifstream modlist(outData.profilesDir / PathUtil::Utf8Path(outData.profileName) / "modlist.txt");
			if (!modlist.is_open()) {
				return false;
			}

			std::string line;
			std::size_t lineNo = 0;
			std::size_t rank = 0;
			while (std::getline(modlist, line)) {
				++lineNo;
				if (lineNo == 1 && line.size() >= 3 &&
					static_cast<unsigned char>(line[0]) == 0xEF &&
					static_cast<unsigned char>(line[1]) == 0xBB &&
					static_cast<unsigned char>(line[2]) == 0xBF) {
					line.erase(0, 3);
				}
				std::string trimmed = TrimAscii(line);
				if (trimmed.empty()) {
					continue;
				}
				const char prefix = trimmed[0];
				if (prefix != '+' && prefix != '-') {
					continue;
				}
				std::string modName = trimmed.substr(1);
				if (modName.empty()) {
					continue;
				}
				const std::string lowerMod = PathUtil::ToLowerAscii(modName);
				if (lowerMod.size() >= 10 && lowerMod.compare(lowerMod.size() - 10, 10, "_separator") == 0) {
					continue;
				}
				if (prefix == '+') {
					if (!outData.enabledRanks.contains(lowerMod)) {
						outData.enabledRanks.emplace(lowerMod, rank++);
						outData.enabledExactNames.emplace(lowerMod, std::move(modName));
					}
				} else {
					outData.disabledMods.insert(lowerMod);
				}
			}

			return true;
		}

		// When BodySlide built it, or a very old date if the record has no readable time.
		std::filesystem::file_time_type BuiltAt(const BuildRecord& record)
		{
			std::chrono::sys_seconds time{};
			std::istringstream(record.time) >> std::chrono::parse("%FT%T%Ez", time);
			// Not clock_cast, which needs a time zone database that Wine/Proton may not have.
			using FileClock = std::filesystem::file_time_type::clock;
			return FileClock::now() - std::chrono::duration_cast<FileClock::duration>(std::chrono::system_clock::now() - time);
		}

		std::filesystem::file_time_type LastChanged(const std::filesystem::path& path)
		{
			std::error_code ec;
			const auto time = std::filesystem::last_write_time(path, ec);
			return ec ? std::filesystem::file_time_type::min() : time;
		}

		bool IsUnderwearOrNeverNudeVariant(std::string_view lowerName)
		{
			return lowerName.find("underwear") != std::string_view::npos ||
			       lowerName.find("nevernude") != std::string_view::npos ||
			       lowerName.find("uniboob") != std::string_view::npos;
		}

		bool IsModernBodyFamily(const CatalogSetEntry& entry)
		{
			const std::string lowerName = PathUtil::ToLowerAscii(entry.name);
			auto hasModernToken = [](std::string_view s) {
				return s.find("3bbb") != std::string_view::npos ||
				       s.find("3ba") != std::string_view::npos ||
				       s.find("bhunp") != std::string_view::npos ||
				       s.find("ube") != std::string_view::npos;
			};
			if (hasModernToken(lowerName)) {
				return true;
			}
			for (const auto& g : entry.groups) {
				if (hasModernToken(PathUtil::ToLowerAscii(g))) {
					return true;
				}
			}
			return false;
		}
	}

	bool Catalog::Scan(const ProjectLocation& loc)
	{
		location_ = loc;
		sets_.clear();
		setIndexByLowerName_.clear();
		candidatesByStem_.clear();
		winnersByStem_.clear();
		excludedStems_.clear();
		conflictLog_.clear();
		presets_.Clear();
		selectedPreset_.clear();
		mo2ProfileName_.clear();
		mo2EnabledModCount_ = 0;
		mo2InstanceRoot_.clear();

		if (!loc.found) {
			return false;
		}

		const std::string projStr = PathUtil::PathToUtf8(loc.projectPath);

		// Load groups & presets first
		groups_.LoadGroups(projStr + "\\SliderGroups");

		std::vector<std::string> emptyFilter;
		presets_.LoadPresets(projStr + "\\SliderPresets", "", emptyFilter, true);

		if (!loc.buildSelectionXmlPath.empty()) {
			BuildSelectionFile bsf(PathUtil::PathToUtf8(loc.buildSelectionXmlPath));
			if (!bsf.fail()) {
				bsf.Get(buildSelection_);
			}
		}

		if (!loc.bodySlideXmlPath.empty()) {
			selectedPreset_ = ReadSelectedPresetFromBodySlideXml(loc.bodySlideXmlPath);
		}

		// Scan SliderSets: *.osp first, then *.xml (first-wins on duplicate set names)
		wxArrayString files;
		wxDir::GetAllFiles(projStr + "\\SliderSets", &files, "*.osp");
		wxDir::GetAllFiles(projStr + "\\SliderSets", &files, "*.xml");

		std::unordered_set<std::string> checkedDirs;
		Mo2InstanceData mo2Data;

		std::size_t order = 0;
		for (const auto& f : files) {
			const std::string fileName = f.ToStdString();
			SliderSetFile doc(fileName);
			if (doc.fail()) {
				continue;
			}

			std::string fileMo2Mod;
			std::size_t fileMo2Rank = (std::numeric_limits<std::size_t>::max)();
			{
				const std::filesystem::path realPath = ResolveRealPath(PathUtil::Utf8Path(fileName));
				if (mo2Data.root.empty() && checkedDirs.insert(PathUtil::PathToUtf8(realPath.parent_path())).second &&
					FindMo2Instance(realPath, mo2Data)) {
					mo2InstanceRoot_ = mo2Data.root;
					if (ReadMo2Modlist(mo2Data)) {
						mo2ProfileName_ = mo2Data.profileName;
						mo2EnabledModCount_ = mo2Data.enabledRanks.size();
					}
				}
				if (!mo2Data.root.empty()) {
					fileMo2Mod = FirstComponentBelow(mo2Data.modsDir, realPath).value_or("");
					if (auto it = mo2Data.enabledRanks.find(PathUtil::ToLowerAscii(fileMo2Mod)); it != mo2Data.enabledRanks.end()) {
						fileMo2Rank = it->second;
					}
				}
			}

			std::vector<std::string> setNames;
			doc.GetSetNamesUnsorted(setNames, false);
			for (const auto& setName : setNames) {
				const std::string lowerName = PathUtil::ToLowerAscii(setName);
				if (setIndexByLowerName_.contains(lowerName)) {
					continue;  // first-wins
				}

				SliderSet ss;
				if (doc.GetSet(setName, ss, true, "", false) != 0) {
					continue;
				}

				std::string outPath = ss.GetOutputPath();
				std::string outFile = ss.GetOutputFile();
				std::string combined = outPath.empty() ? outFile : (outPath + "\\" + outFile);
				std::string stem = PathUtil::ExtractMeshStem(combined);
				if (stem.empty()) {
					continue;
				}

				CatalogSetEntry entry;
				entry.name = setName;
				entry.sourceFile = fileName;
				entry.dataFolder = ss.GetDefaultDataFolder();
				entry.inputFile = ss.GetInputFile();
				entry.outputPath = std::move(outPath);
				entry.outputFile = std::move(outFile);
				entry.outputStem = stem;
				entry.genWeights = ss.GenWeights();
				entry.preventMorphFile = ss.PreventMorphFile();
				entry.keepZappedShapes = ss.KeepZappedShapes();
				entry.isAddOn = doc.IsAddOn(setName);
				entry.scanOrder = order++;
				entry.mo2ModName = fileMo2Mod;
				entry.mo2PriorityRank = fileMo2Rank;

				entry.sliderNames.reserve(ss.size());
				for (std::size_t i = 0; i < ss.size(); ++i) {
					entry.sliderNames.push_back(ss[i].name);
					if (ChangesShape(ss[i]) && (ss[i].defSmallValue != 0.0f || ss[i].defBigValue != 0.0f)) {
						entry.sliderDefaults.push_back({ ss[i].name, ss[i].defSmallValue, ss[i].defBigValue, ss[i].bInvert });
					}
				}

				groups_.GetOutfitGroups(setName, entry.groups);

				const std::size_t idx = sets_.size();
				setIndexByLowerName_[lowerName] = idx;
				candidatesByStem_[stem].push_back(idx);
				sets_.push_back(std::move(entry));
			}
		}

		return true;
	}

	void Catalog::ResolveConflicts(
		const std::unordered_map<std::string, std::string>& iniOutputChoices,
		const std::string& dataFolder,
		const InstalledBodies& installedBodies,
		const std::vector<std::string>& neverBuild)
	{
		winnersByStem_.clear();
		excludedStems_.clear();
		conflictLog_.clear();

		auto resolveOne = [&](const std::string& stem, const std::vector<std::size_t>& indices, const std::unordered_set<std::string>& bodyGroups) {
			if (indices.empty()) {
				return;
			}

			if (indices.size() == 1) {
				winnersByStem_[stem] = &sets_[indices[0]];
				return;
			}

			auto findCandidate = [&](const std::string& setName) -> const CatalogSetEntry* {
				if (setName.empty()) {
					return nullptr;
				}
				for (std::size_t idx : indices) {
					if (PathUtil::EqualsInsens(sets_[idx].name, setName)) {
						return &sets_[idx];
					}
				}
				return nullptr;
			};

			const auto bodyIt = installedBodies.find(stem);
			const InstalledBody* body = bodyIt != installedBodies.end() && !bodyIt->second.setNames.empty() ? &bodyIt->second : nullptr;
			const auto isInstalled = [&](const CatalogSetEntry& set) {
				return body && std::ranges::contains(body->setNames, set.name);
			};
			// What was once chosen in BodySlide must not replace the body the player has now.
			const auto stillApplies = [&](const CatalogSetEntry& set, std::filesystem::file_time_type chosenAt) {
				return !body || isInstalled(set) || (body->builtByAutoSlide && chosenAt > body->time);
			};
			const BuildRecord* record = buildSelection_.GetLatestBuildRecord(stem, dataFolder);
			if (!record && stem.rfind("meshes\\", 0) == 0) {
				record = buildSelection_.GetLatestBuildRecord(stem.substr(7), dataFolder);
			}

			const CatalogSetEntry* winner = nullptr;
			std::string reason;

			// 1. INI [OutputChoice]
			for (const auto& [iniStem, iniSet] : iniOutputChoices) {
				if (PathUtil::ExtractMeshStem(iniStem) == stem || PathUtil::NormalizeDataRelPath(iniStem) == stem) {
					if (auto* cand = findCandidate(iniSet)) {
						winner = cand;
						reason = "INI [OutputChoice]";
						break;
					}
				}
			}

			// 2. BuildSelection.xml <OutputChoice>, which has no date. For a body, its last build says more.
			if (!winner && !(body && record)) {
				std::string choice = buildSelection_.GetOutputChoice(stem);
				if (choice.empty() && stem.rfind("meshes\\", 0) == 0) {
					choice = buildSelection_.GetOutputChoice(stem.substr(7));
				}
				if (choice.empty()) {
					for (const auto& [k, v] : buildSelection_.GetOutputChoices()) {
						if (PathUtil::ExtractMeshStem(k) == stem) {
							choice = v;
							break;
						}
					}
				}
				if (auto* cand = findCandidate(choice); cand && stillApplies(*cand, LastChanged(location_.buildSelectionXmlPath))) {
					winner = cand;
					reason = "BuildSelection <OutputChoice>";
				}
			}

			// 3. BuildSelection.xml latest <Built>
			if (!winner && record) {
				if (auto* cand = findCandidate(record->set); cand && stillApplies(*cand, BuiltAt(*record))) {
					winner = cand;
					reason = "BuildSelection latest <Built>";
				}
			}

			if (!winner) {
				std::vector<std::size_t> pool = indices;

				// 4. MO2 mod priority rank (lower rank = higher priority)
				std::size_t bestRank = (std::numeric_limits<std::size_t>::max)();
				for (std::size_t idx : pool) {
					if (sets_[idx].mo2PriorityRank < bestRank) {
						bestRank = sets_[idx].mo2PriorityRank;
					}
				}
				if (bestRank != (std::numeric_limits<std::size_t>::max)()) {
					std::vector<std::size_t> narrowed;
					for (std::size_t idx : pool) {
						if (sets_[idx].mo2PriorityRank == bestRank) {
							narrowed.push_back(idx);
						}
					}
					if (!narrowed.empty()) {
						pool = std::move(narrowed);
						if (pool.size() == 1) {
							winner = &sets_[pool[0]];
							reason = "MO2 mod priority (" + winner->mo2ModName + ")";
						}
					}
				}

				// 5. The set the installed body was made from
				if (!winner && pool.size() > 1) {
					std::vector<std::size_t> installed;
					std::ranges::copy_if(pool, std::back_inserter(installed), [&](std::size_t idx) {
						return isInstalled(sets_[idx]);
					});
					if (!installed.empty()) {
						pool = std::move(installed);
						if (pool.size() == 1) {
							winner = &sets_[pool[0]];
							reason = "Same shapes as the installed body";
						}
					}
				}

				// 6. Non-underwear / non-nevernude / non-uniboob filter
				if (!winner && pool.size() > 1) {
					std::vector<std::size_t> normal;
					for (std::size_t idx : pool) {
						if (!IsUnderwearOrNeverNudeVariant(PathUtil::ToLowerAscii(sets_[idx].name))) {
							normal.push_back(idx);
						}
					}
					if (!normal.empty() && normal.size() < pool.size()) {
						pool = std::move(normal);
						if (pool.size() == 1) {
							winner = &sets_[pool[0]];
							reason = bestRank != (std::numeric_limits<std::size_t>::max)()
								? ("MO2 mod priority / non-underwear (" + winner->mo2ModName + ")")
								: "Non-underwear variant";
						}
					}
				}

				// 7. Body-family group affinity
				if (!winner && pool.size() > 1 && !bodyGroups.empty()) {
					std::size_t bestScore = 0;
					for (std::size_t idx : pool) {
						std::size_t score = 0;
						for (const auto& g : sets_[idx].groups) {
							if (bodyGroups.contains(PathUtil::ToLowerAscii(g))) {
								++score;
							}
						}
						if (score > bestScore) {
							bestScore = score;
						}
					}
					if (bestScore > 0) {
						std::vector<std::size_t> narrowed;
						for (std::size_t idx : pool) {
							std::size_t score = 0;
							for (const auto& g : sets_[idx].groups) {
								if (bodyGroups.contains(PathUtil::ToLowerAscii(g))) {
									++score;
								}
							}
							if (score == bestScore) {
								narrowed.push_back(idx);
							}
						}
						if (!narrowed.empty()) {
							pool = std::move(narrowed);
							if (pool.size() == 1) {
								winner = &sets_[pool[0]];
								reason = "Group affinity";
							}
						}
					}
				}

				// 8. Body-stem modern family tie-breaker (for non-MO2 setups)
				if (!winner && pool.size() > 1 && IsBodyStem(stem)) {
					std::vector<std::size_t> modern;
					for (std::size_t idx : pool) {
						if (IsModernBodyFamily(sets_[idx])) {
							modern.push_back(idx);
						}
					}
					if (!modern.empty() && modern.size() < pool.size()) {
						pool = std::move(modern);
						if (pool.size() == 1) {
							winner = &sets_[pool[0]];
							reason = "Modern body family";
						}
					}
				}

				// 9. First in scan order (*.osp before *.xml)
				if (!winner) {
					winner = &sets_[pool[0]];
					reason = bestRank != (std::numeric_limits<std::size_t>::max)()
						? ("MO2 mod priority / scan order (" + winner->mo2ModName + ")")
						: "First in scan order";
				}
			}

			winnersByStem_[stem] = winner;

			ConflictResolution cr;
			cr.outputStem = stem;
			cr.winnerSetName = winner->name;
			cr.reason = std::move(reason);
			for (std::size_t idx : indices) {
				cr.candidates.push_back(sets_[idx].name);
			}
			conflictLog_.push_back(std::move(cr));
		};

		// Bodies first: armor made for the same body family as the winning body sets is preferred.
		std::unordered_set<std::string> lowerBodyGroups;
		for (const auto& [stem, indices] : candidatesByStem_) {
			if (IsBodyStem(stem)) {
				resolveOne(stem, indices, {});
			}
		}
		for (const auto& stem : { kFemaleBodyStem, kMaleBodyStem }) {
			if (const auto* body = FindWinnerByStem(stem)) {
				for (const auto& g : body->groups) {
					lowerBodyGroups.insert(PathUtil::ToLowerAscii(g));
				}
			}
		}

		const auto isLeftOut = [&](const CatalogSetEntry& set) {
			const auto named = [&](const std::string& name) {
				return std::ranges::any_of(neverBuild, [&](const std::string& pattern) { return PathUtil::GlobMatchInsens(pattern, name); });
			};
			return named(set.name) || std::ranges::any_of(set.groups, named);
		};
		for (const auto& [stem, indices] : candidatesByStem_) {
			if (IsBodyStem(stem)) {
				continue;
			}
			if (neverBuild.empty() || IsSkinStem(stem)) {
				resolveOne(stem, indices, lowerBodyGroups);
				continue;
			}
			std::vector<std::size_t> kept;
			std::ranges::copy_if(indices, std::back_inserter(kept), [&](std::size_t idx) { return !isLeftOut(sets_[idx]); });
			if (kept.empty()) {
				excludedStems_.insert(stem);
			} else {
				resolveOne(stem, kept, lowerBodyGroups);
			}
		}
	}

	bool Catalog::IsExcluded(const std::string& stem) const
	{
		return excludedStems_.contains(PathUtil::ExtractMeshStem(stem));
	}

	std::optional<std::string> Catalog::FindPreset(const std::string& name) const
	{
		std::vector<std::string> names;
		const_cast<PresetCollection&>(presets_).GetPresetNames(names);
		auto found = std::ranges::find(names, name);
		if (found == names.end()) {
			found = std::ranges::find_if(names, [&](const std::string& n) { return PathUtil::EqualsInsens(n, name); });
		}
		return found == names.end() ? std::nullopt : std::optional(*found);
	}

	std::vector<SliderDefault> Catalog::DefaultsToMatchBody(
		const CatalogSetEntry& set,
		const CatalogSetEntry& body,
		const CatalogSetEntry* otherBody)
	{
		const auto hasSlider = [](const CatalogSetEntry& entry, const std::string& name) {
			return std::ranges::find(entry.sliderNames, name) != entry.sliderNames.end();
		};
		const auto findDefault = [](const CatalogSetEntry& entry, const std::string& name) {
			const auto it = std::ranges::find(entry.sliderDefaults, name, &SliderDefault::name);
			return it == entry.sliderDefaults.end() ? nullptr : &*it;
		};

		std::vector<SliderDefault> out;
		for (const auto& own : set.sliderDefaults) {
			const auto* wanted = findDefault(body, own.name);
			if (!hasSlider(body, own.name) || own.inverted != (wanted && wanted->inverted)) {
				continue;
			}
			const SliderDefault value = wanted ? *wanted : SliderDefault{ own.name };
			if (value.small != own.small || value.big != own.big) {
				out.push_back(value);
			}
		}
		for (const auto& wanted : body.sliderDefaults) {
			if (!wanted.inverted && hasSlider(set, wanted.name) && !findDefault(set, wanted.name)) {
				out.push_back(wanted);
			}
		}

		if (!out.empty() && otherBody) {
			const auto shared = [&](const CatalogSetEntry& entry) {
				return std::ranges::count_if(set.sliderNames, [&](const std::string& name) { return hasSlider(entry, name); });
			};
			if (shared(*otherBody) >= shared(body)) {
				out.clear();
			}
		}
		return out;
	}

	bool Catalog::PresetFits(const std::string& presetName, const std::string& bodyStem) const
	{
		std::vector<std::string> presetGroups;
		const_cast<PresetCollection&>(presets_).GetPresetGroups(presetName, presetGroups);
		bool bodyHasGroups = false;
		if (const auto it = candidatesByStem_.find(bodyStem); it != candidatesByStem_.end()) {
			for (const std::size_t idx : it->second) {
				for (const auto& group : sets_[idx].groups) {
					bodyHasGroups = true;
					if (std::ranges::any_of(presetGroups, [&](const std::string& g) { return PathUtil::EqualsInsens(g, group); })) {
						return true;
					}
				}
			}
		}
		return presetGroups.empty() || !bodyHasGroups;
	}

	std::optional<Catalog::BodySlidePreset> Catalog::FindBodySlidePreset(const std::string& bodyStem, const std::string& dataFolder) const
	{
		// Newer BodySlide versions record what each file was built with.
		const BuildRecord* record = buildSelection_.GetLatestBuildRecord(bodyStem, dataFolder);
		if (!record) {
			record = buildSelection_.GetLatestBuildRecord(bodyStem.substr(std::string_view("meshes\\").size()), dataFolder);
		}
		if (record) {
			if (const auto name = FindPreset(record->preset)) {
				return BodySlidePreset{ { *name, "you built your body with it in BodySlide" }, BuiltAt(*record) };
			}
		}

		// Older ones only remember the preset that was selected last.
		if (const auto name = FindPreset(selectedPreset_); name && PresetFits(*name, bodyStem)) {
			return BodySlidePreset{ { *name, "you used it last in BodySlide" }, LastChanged(location_.bodySlideXmlPath) };
		}
		return std::nullopt;
	}

	std::string Catalog::FindInGameBodyMod(const std::filesystem::path& dataDir)
	{
		std::error_code ec;
		if (std::filesystem::is_regular_file(dataDir / "SKSE" / "Plugins" / "OBody.dll", ec)) {
			return "OBody NG";
		}
		// RaceMenu's BodyGen reads <plugin name>\templates.ini and morphs.ini from here.
		const auto bodyGenDir = dataDir / "meshes" / "actors" / "character" / "BodyGenData";
		for (const auto& entry : std::filesystem::directory_iterator(bodyGenDir, ec)) {
			if (std::filesystem::is_regular_file(entry.path() / "morphs.ini", ec)) {
				return "BodyGen";
			}
		}
		return {};
	}

	std::optional<PresetChoice> Catalog::ChoosePresetBySetting(
		const std::string& setting,
		const std::string& inGameBodyMod,
		const std::string& bodyStem) const
	{
		if (setting.empty()) {
			return PresetChoice{ "", "sPreset is empty" };
		}
		if (PathUtil::EqualsInsens(setting, "@body")) {
			return std::nullopt;
		}
		if (!PathUtil::EqualsInsens(setting, "auto")) {
			// A CBBE preset says nothing about men, so their body keeps its own shape.
			const auto& otherBody = bodyStem == kMaleBodyStem ? kFemaleBodyStem : kMaleBodyStem;
			if (const auto name = FindPreset(setting); name && (PresetFits(*name, bodyStem) || !PresetFits(*name, otherBody))) {
				return PresetChoice{ *name, "named in sPreset" };
			}
		}
		if (!inGameBodyMod.empty()) {
			return PresetChoice{ "", inGameBodyMod + " shapes bodies in game" };
		}
		return std::nullopt;
	}

	PresetChoice Catalog::ChoosePresetOfBody(
		const std::string& bodyStem,
		const std::string& dataFolder,
		const InstalledBody& installed) const
	{
		const auto bodySlide = FindBodySlidePreset(bodyStem, dataFolder);
		const bool changedSince = installed.builtByAutoSlide && bodySlide && bodySlide->time > installed.time;
		if (installed.preset && !changedSince) {
			return { *installed.preset, "your current body has this shape" };
		}
		if (bodySlide) {
			return bodySlide->choice;
		}
		return { "", "your body matches no installed preset and BodySlide has none selected" };
	}

	bool Catalog::IsBodyStem(const std::string& normalizedStem)
	{
		return normalizedStem == kFemaleBodyStem || normalizedStem == kMaleBodyStem;
	}

	bool Catalog::IsSkinStem(const std::string& normalizedStem)
	{
		static constexpr std::string_view kPrefix = "meshes\\actors\\character\\character assets\\";
		if (normalizedStem.rfind(kPrefix, 0) != 0) {
			return false;
		}
		const std::string_view file = std::string_view(normalizedStem).substr(kPrefix.size());
		return file.find("body") != std::string_view::npos ||
		       file.find("hands") != std::string_view::npos ||
		       file.find("feet") != std::string_view::npos;
	}

	void Catalog::SetMo2PriorityOverridesForTesting(const std::unordered_map<std::string, std::size_t>& setNameToRank)
	{
		for (auto& s : sets_) {
			if (auto it = setNameToRank.find(s.name); it != setNameToRank.end()) {
				s.mo2PriorityRank = it->second;
				if (s.mo2ModName.empty()) {
					s.mo2ModName = "TestMod";
				}
			}
		}
	}

	const CatalogSetEntry* Catalog::FindSetByName(const std::string& name) const
	{
		auto it = setIndexByLowerName_.find(PathUtil::ToLowerAscii(name));
		if (it == setIndexByLowerName_.end()) {
			return nullptr;
		}
		return &sets_[it->second];
	}

	const CatalogSetEntry* Catalog::FindWinnerByStem(const std::string& stem) const
	{
		auto it = winnersByStem_.find(PathUtil::ExtractMeshStem(stem));
		if (it == winnersByStem_.end()) {
			return nullptr;
		}
		return it->second;
	}

	Mo2OutputModResult Catalog::ResolveMo2OutputModFromInstance(
		const std::filesystem::path& instanceRoot,
		std::string_view modName)
	{
		Mo2OutputModResult res;
		Mo2InstanceData data;
		if (instanceRoot.empty() || !ReadMo2Directories(instanceRoot, data)) {
			return res;
		}
		res.profileName = data.profileName;
		res.overwriteDir = data.overwriteDir;

		const std::string trimmed = TrimAscii(modName);
		if (trimmed.empty() || !ReadMo2Modlist(data)) {
			res.status = Mo2OutputModResult::Status::NotInModlist;
			return res;
		}

		const std::string lowerTarget = PathUtil::ToLowerAscii(trimmed);
		if (auto it = data.enabledExactNames.find(lowerTarget); it != data.enabledExactNames.end()) {
			const std::filesystem::path candidateDir = data.modsDir / PathUtil::Utf8Path(it->second);
			res.dir = candidateDir;
			res.matchedModName = it->second;
			if (auto rit = data.enabledRanks.find(lowerTarget); rit != data.enabledRanks.end()) {
				res.priorityRank = rit->second;
			}
			std::error_code ec;
			if (std::filesystem::is_directory(candidateDir, ec)) {
				res.status = Mo2OutputModResult::Status::Enabled;
			} else {
				res.status = Mo2OutputModResult::Status::DirMissing;
			}
			return res;
		}

		if (data.disabledMods.contains(lowerTarget)) {
			res.status = Mo2OutputModResult::Status::DisabledInModlist;
			return res;
		}

		res.status = Mo2OutputModResult::Status::NotInModlist;
		return res;
	}

	Mo2OutputModResult Catalog::ResolveMo2OutputMod(
		std::string_view modName,
		const std::filesystem::path& fallbackProbeDataDir) const
	{
		std::filesystem::path instanceRoot = mo2InstanceRoot_;
		if (instanceRoot.empty() && !fallbackProbeDataDir.empty()) {
			for (const auto& probeRel : {
					 std::filesystem::path("SKSE") / "Plugins" / "AutoSlide.dll",
					 std::filesystem::path("SKSE") / "Plugins" / "AutoSlide.ini" }) {
				const auto probePath = fallbackProbeDataDir / probeRel;
				std::error_code ec;
				if (!std::filesystem::is_regular_file(probePath, ec)) {
					continue;
				}
				Mo2InstanceData data;
				if (FindMo2Instance(ResolveRealPath(probePath), data)) {
					instanceRoot = data.root;
					break;
				}
			}
		}

		return ResolveMo2OutputModFromInstance(instanceRoot, modName);
	}
}
