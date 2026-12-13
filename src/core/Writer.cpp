// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/Writer.h"
#include "core/Fingerprint.h"
#include "core/PathUtil.h"
#include "utils/PlatformUtil.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <fstream>
#include <limits>
#include <thread>
#include <utility>

namespace AutoSlide
{
	namespace
	{
		bool IsSupportedNifVersion(const nifly::NiVersion& version)
		{
			return version.IsMW() || version.IsOB() || version.IsFO3() || version.IsSK() ||
			       version.IsSSE() || version.IsFO4() || version.IsFO76() || version.IsSF() ||
			       version.IsSpecial();
		}

		std::string ResolveHeaderString(const nifly::NiHeader& hdr, const nifly::NiStringRef& ref)
		{
			if (hdr.GetVersion().File() < nifly::V20_1_0_3) {
				return ref.get();
			}
			std::uint32_t idx = ref.GetIndex();
			const std::uint32_t numStrings = hdr.GetStringCount();
			if (idx != nifly::NIF_NPOS && numStrings > 0 && idx >= numStrings) {
				idx -= numStrings;
			}
			return hdr.GetStringById(idx);
		}

		OutputNifLayout ResolveLayout(const CommitRequest& req)
		{
			if (req.explicitLayout.has_value()) {
				return *req.explicitLayout;
			}
			return req.genWeights ? OutputNifLayout::GenWeights : OutputNifLayout::SingleNoSuffix;
		}

		bool HaveSameOffsets(const MorphData& a, const MorphData& b, float maxDelta)
		{
			return std::ranges::all_of(a.offsets, [&](const auto& item) {
				const auto it = b.offsets.find(item.first);
				const nifly::Vector3 other = it == b.offsets.end() ? nifly::Vector3() : it->second;
				return item.second.DistanceTo(other) <= maxDelta;
			});
		}
	}

	std::vector<std::string> Writer::NifRelPaths(const std::string& outputStem, OutputNifLayout layout)
	{
		switch (layout) {
		case OutputNifLayout::GenWeights:
			return { outputStem + "_0.nif", outputStem + "_1.nif" };
		case OutputNifLayout::SingleZeroOnly:
			return { outputStem + "_0.nif" };
		case OutputNifLayout::SingleOneOnly:
			return { outputStem + "_1.nif" };
		case OutputNifLayout::SingleNoSuffix:
		default:
			return { outputStem + ".nif" };
		}
	}

	NifQuickMeta Writer::InspectNifStream(std::istream& in, bool needAutoSlide, bool needBodyTri)
	{
		NifQuickMeta meta;
		if (!in) {
			return meta;
		}

		try {
			const std::streampos startPos = in.tellg();
			if (startPos == std::streampos(-1)) {
				return meta;
			}

			in.seekg(0, std::ios::end);
			const std::streampos endPos = in.tellg();
			in.seekg(startPos, std::ios::beg);
			if (!in) {
				return meta;
			}

			nifly::NiHeader hdr;
			nifly::NiIStream stream(&in, &hdr);
			hdr.Get(stream);

			if (!hdr.IsValid() || in.fail()) {
				return meta;
			}

			const auto& ver = hdr.GetVersion();
			if (!IsSupportedNifVersion(ver)) {
				return meta;
			}

			meta.valid = true;
			if (!needAutoSlide && !needBodyTri) {
				return meta;
			}

			if (ver.File() >= nifly::V20_1_0_1) {
				const bool wantMarker = needAutoSlide && (hdr.FindStringId("AutoSlide") != nifly::NIF_NPOS);
				const bool wantBodyTri = needBodyTri && (hdr.FindStringId("BODYTRI") != nifly::NIF_NPOS);
				if (!wantMarker && !wantBodyTri) {
					return meta;
				}

				if (ver.File() >= nifly::V20_2_0_5) {
					const std::streampos blocksStart = in.tellg();
					const std::uint32_t numBlocks = hdr.GetNumBlocks();
					std::vector<std::uint64_t> offsets(numBlocks);
					std::uint64_t totalBlocksSize = 0;
					for (std::uint32_t i = 0; i < numBlocks; ++i) {
						offsets[i] = totalBlocksSize;
						totalBlocksSize += hdr.GetBlockSize(i);
					}

					if (blocksStart == std::streampos(-1) ||
						(endPos != std::streampos(-1) &&
						 static_cast<std::uint64_t>(blocksStart) + totalBlocksSize > static_cast<std::uint64_t>(endPos))) {
						meta.valid = false;
						return meta;
					}

					std::vector<std::pair<std::uint32_t, std::string>> autoSlideCandidates;
					for (std::uint32_t i = 0; i < numBlocks; ++i) {
						if (hdr.GetBlockTypeStringById(i) != "NiStringExtraData") {
							continue;
						}
						in.clear();
						in.seekg(blocksStart + static_cast<std::streamoff>(offsets[i]), std::ios::beg);
						if (!in) {
							meta.valid = false;
							return meta;
						}
						nifly::NiStringExtraData extra;
						extra.Get(stream);
						if (in.fail()) {
							meta.valid = false;
							return meta;
						}

						const std::string name = ResolveHeaderString(hdr, extra.name);
						const std::string val = ResolveHeaderString(hdr, extra.stringData);
						if (wantBodyTri && !meta.hasBodyTri && name == "BODYTRI" && !val.empty()) {
							meta.hasBodyTri = true;
							meta.bodyTriPath = val;
						}
						if (wantMarker && name == "AutoSlide") {
							autoSlideCandidates.emplace_back(i, val);
						}
					}

					if (wantMarker && !autoSlideCandidates.empty()) {
						in.clear();
						in.seekg(blocksStart + static_cast<std::streamoff>(totalBlocksSize), std::ios::beg);
						if (in) {
							hdr.GetFooter(stream);
						}
						std::uint32_t rootId = 0;
						if (!hdr.GetRootBlockIds().empty()) {
							rootId = hdr.GetRootBlockIds().front();
						}
						if (rootId < numBlocks) {
							auto* factory = nifly::NiFactoryRegister::Get().GetFactoryByName(hdr.GetBlockTypeStringById(rootId));
							if (factory) {
								in.clear();
								in.seekg(blocksStart + static_cast<std::streamoff>(offsets[rootId]), std::ios::beg);
								if (in) {
									auto rootObj = factory->Load(stream);
									if (auto* rootNet = dynamic_cast<nifly::NiObjectNET*>(rootObj.get())) {
										for (const auto& ref : rootNet->extraDataRefs) {
											for (const auto& [cid, val] : autoSlideCandidates) {
												if (ref.index == cid) {
													if (auto fp = Fingerprint::ParseMarker(val)) {
														meta.hasAutoSlideMarker = true;
														meta.autoSlideFingerprint = *fp;
														meta.presetBaked = Fingerprint::MarkerHasBakedPreset(val);
														return meta;
													}
												}
											}
										}
									}
								}
							}
						}
					}

					return meta;
				}
			}

			// Fallback for pre-20.2.0.5 NIFs
			in.clear();
			in.seekg(startPos, std::ios::beg);
			nifly::NifFile nif;
			if (nif.Load(in) != 0 || !nif.IsValid()) {
				meta.valid = false;
				return meta;
			}

			auto& fullHdr = nif.GetHeader();
			if (needAutoSlide) {
				if (auto* root = nif.GetRootNode()) {
					for (const auto& ref : root->extraDataRefs) {
						auto* extra = fullHdr.GetBlock<nifly::NiStringExtraData>(ref);
						if (extra && extra->name.get() == "AutoSlide") {
							if (auto fp = Fingerprint::ParseMarker(extra->stringData.get())) {
								meta.hasAutoSlideMarker = true;
								meta.autoSlideFingerprint = *fp;
								meta.presetBaked = Fingerprint::MarkerHasBakedPreset(extra->stringData.get());
								break;
							}
						}
					}
				}
			}

			if (needBodyTri) {
				for (std::uint32_t id = 0; id < fullHdr.GetNumBlocks(); ++id) {
					auto* extra = fullHdr.GetBlock<nifly::NiStringExtraData>(id);
					if (extra && extra->name.get() == "BODYTRI") {
						const std::string val = extra->stringData.get();
						if (!val.empty()) {
							meta.hasBodyTri = true;
							meta.bodyTriPath = val;
							break;
						}
					}
				}
			}

			return meta;
		} catch (...) {
			return NifQuickMeta{};
		}
	}

	OwnershipInfo Writer::ReadLooseNifInfo(const std::filesystem::path& nifPath, bool checkBodyTri)
	{
		OwnershipInfo info;

		std::error_code ec;
		if (!std::filesystem::is_regular_file(nifPath, ec)) {
			info.ownership = FileOwnership::Missing;
			return info;
		}

		std::ifstream in(nifPath, std::ios::in | std::ios::binary);
		if (!in.is_open()) {
			info.ownership = FileOwnership::Corrupt;
			return info;
		}

		const NifQuickMeta meta = InspectNifStream(in, true, checkBodyTri);
		if (!meta.valid) {
			info.ownership = FileOwnership::Corrupt;
			return info;
		}

		info.hasBodyTri = meta.hasBodyTri;
		info.bodyTriPath = meta.bodyTriPath;

		if (meta.hasAutoSlideMarker) {
			info.ownership = FileOwnership::Owned;
			info.fingerprint = meta.autoSlideFingerprint;
			info.presetBaked = meta.presetBaked;
			return info;
		}

		info.ownership = FileOwnership::Foreign;
		return info;
	}

	OwnershipInfo Writer::ReadAutoSlideMarker(const std::filesystem::path& nifPath)
	{
		return ReadLooseNifInfo(nifPath, false);
	}

	std::size_t Writer::CleanupStaleTempFiles(const std::vector<std::filesystem::path>& dirs)
	{
		std::size_t removed = 0;
		for (const auto& dir : dirs) {
			std::error_code ec;
			if (!std::filesystem::is_directory(dir, ec)) {
				continue;
			}
			for (const auto& entry : std::filesystem::directory_iterator(dir, ec)) {
				if (ec) {
					break;
				}
				if (!entry.is_regular_file(ec)) {
					continue;
				}
				const std::string fname = PathUtil::ToLowerAscii(PathUtil::PathToUtf8(entry.path().filename()));
				if (fname.size() >= 14 && fname.compare(fname.size() - 14, 14, ".autoslide.tmp") == 0) {
					std::error_code rmEc;
					if (std::filesystem::remove(entry.path(), rmEc)) {
						++removed;
					}
				}
			}
		}
		return removed;
	}

	ManifestFileStamp Writer::StampFile(const std::filesystem::path& baseDir, const std::string& relPath)
	{
		const std::filesystem::path path = baseDir / PathUtil::Utf8Path(relPath);
		std::error_code ec;
		const auto size = std::filesystem::file_size(path, ec);
		const auto mtime = std::filesystem::last_write_time(path, ec);

		ManifestFileStamp stamp;
		stamp.relPath = PathUtil::NormalizeDataRelPath(relPath);
		stamp.fileSize = ec ? 0ULL : static_cast<std::uint64_t>(size);
		stamp.mtimeTicks = ec ? 0LL : static_cast<std::int64_t>(mtime.time_since_epoch().count());
		return stamp;
	}

	bool Writer::BackupFile(
		const std::filesystem::path& source,
		const std::filesystem::path& backupDir,
		const std::string& relPath,
		std::string& outError)
	{
		const std::filesystem::path dest = backupDir / PathUtil::Utf8Path(relPath);
		std::error_code ec;
		std::filesystem::create_directories(dest.parent_path(), ec);
		if (!::CopyFileW(source.c_str(), dest.c_str(), FALSE)) {
			outError = "Could not back up '" + PathUtil::PathToUtf8(source) + "' (err=" + std::to_string(::GetLastError()) + ")";
			return false;
		}
		return true;
	}

	bool Writer::BackupBytes(
		const std::string& bytes,
		const std::filesystem::path& backupDir,
		const std::string& relPath,
		std::string& outError)
	{
		const std::filesystem::path dest = backupDir / PathUtil::Utf8Path(relPath);
		std::error_code ec;
		std::filesystem::create_directories(dest.parent_path(), ec);
		std::ofstream out(dest, std::ios::out | std::ios::binary | std::ios::trunc);
		out.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
		out.flush();
		if (!out.good()) {
			outError = "Could not back up the original of '" + relPath + "'";
			return false;
		}
		return true;
	}

	CommitResult Writer::CommitUnit(const CommitRequest& req)
	{
		CommitResult res;

		const OutputNifLayout layout = ResolveLayout(req);
		const auto relNifs = NifRelPaths(req.outputStem, layout);
		std::vector<std::filesystem::path> targetNifs;
		for (const auto& rel : relNifs) {
			targetNifs.push_back(req.dataDir / PathUtil::Utf8Path(rel));
		}
		const std::filesystem::path targetTri = std::filesystem::path((req.dataDir / PathUtil::Utf8Path(req.outputStem)).native() + L".tri");

		if (!req.allowForeignOverwrite) {
			bool allNifsMissing = true;
			bool anyNifOwned = false;
			for (const auto& p : targetNifs) {
				const auto own = ReadAutoSlideMarker(p);
				if (own.ownership == FileOwnership::Foreign || own.ownership == FileOwnership::Corrupt) {
					res.status = CommitStatus::ForeignFileProtected;
					res.errorMessage = "Refused to overwrite foreign/unmarked NIF: " + PathUtil::PathToUtf8(p);
					return res;
				}
				if (own.ownership == FileOwnership::Owned) {
					allNifsMissing = false;
					anyNifOwned = true;
				}
			}

			if (req.tri) {
				std::error_code ec;
				if (std::filesystem::is_regular_file(targetTri, ec)) {
					const std::string triUtf8 = PathUtil::PathToUtf8(targetTri);
					if (!IsBodyTriFile(triUtf8) || (allNifsMissing && !anyNifOwned && req.backupDir.empty())) {
						res.status = CommitStatus::ForeignFileProtected;
						res.errorMessage = "Refused to overwrite foreign TRI file: " + triUtf8;
						return res;
					}
				}
			}
		}

		std::error_code ec;
		if (targetNifs[0].has_parent_path()) {
			std::filesystem::create_directories(targetNifs[0].parent_path(), ec);
			if (ec) {
				res.status = CommitStatus::DirectoryCreateFailed;
				res.errorMessage = "Failed to create output directory: " + PathUtil::PathToUtf8(targetNifs[0].parent_path());
				return res;
			}
		}

		struct PendingMove
		{
			std::filesystem::path tmp;
			std::filesystem::path finalPath;
			std::string relPath;
		};
		std::vector<PendingMove> moves;

		auto cleanupTemps = [&]() {
			std::error_code rmEc;
			for (const auto& m : moves) {
				std::filesystem::remove(m.tmp, rmEc);
			}
		};

		nifly::NifSaveOptions saveOpts;
		saveOpts.optimize = false;

		auto stageNif = [&](nifly::NifFile* nif, const std::filesystem::path& finalPath, const std::string& relPath) -> bool {
			if (!nif) {
				return false;
			}
			std::filesystem::path tmp = finalPath;
			tmp += L".autoslide.tmp";
			std::ofstream out(tmp, std::ios::out | std::ios::binary | std::ios::trunc);
			if (!out.is_open()) {
				res.status = CommitStatus::TempWriteFailed;
				res.errorMessage = "Failed to open temp NIF for writing: " + PathUtil::PathToUtf8(tmp);
				return false;
			}
			if (nif->Save(out, saveOpts) != 0) {
				res.status = CommitStatus::TempWriteFailed;
				res.errorMessage = "nifly::NifFile::Save failed for: " + PathUtil::PathToUtf8(tmp);
				return false;
			}
			out.flush();
			out.close();
			moves.push_back(PendingMove{ tmp, finalPath, relPath });
			return true;
		};

		switch (layout) {
		case OutputNifLayout::GenWeights:
			if (!stageNif(req.nifSmall, targetNifs[0], relNifs[0]) ||
				!stageNif(req.nifBig, targetNifs[1], relNifs[1])) {
				cleanupTemps();
				return res;
			}
			break;
		case OutputNifLayout::SingleZeroOnly:
			if (!stageNif(req.nifSmall ? req.nifSmall : req.nifBig, targetNifs[0], relNifs[0])) {
				cleanupTemps();
				return res;
			}
			break;
		case OutputNifLayout::SingleOneOnly:
			if (!stageNif(req.nifBig, targetNifs[0], relNifs[0])) {
				cleanupTemps();
				return res;
			}
			break;
		case OutputNifLayout::SingleNoSuffix:
		default:
			if (!stageNif(req.nifBig, targetNifs[0], relNifs[0])) {
				cleanupTemps();
				return res;
			}
			break;
		}

		if (req.tri) {
			std::filesystem::path tmpTri = targetTri;
			tmpTri += L".autoslide.tmp";
			if (!req.tri->Write(PathUtil::PathToUtf8(tmpTri))) {
				res.status = CommitStatus::TempWriteFailed;
				res.errorMessage = "Failed to write temp TRI: " + PathUtil::PathToUtf8(tmpTri);
				cleanupTemps();
				return res;
			}
			// Committed before the NIFs: a marked NIF on disk then proves its .tri is from the same build,
			// which is what lets an interrupted batch be picked up again.
			moves.insert(moves.begin(), PendingMove{ tmpTri, targetTri, req.outputStem + ".tri" });
		}

		if (!req.backupDir.empty()) {
			bool anyOwnedNif = false;
			std::vector<std::pair<std::filesystem::path, std::string>> toBackUp;
			for (std::size_t i = 0; i < targetNifs.size(); ++i) {
				const auto own = ReadAutoSlideMarker(targetNifs[i]).ownership;
				if (own == FileOwnership::Owned) {
					anyOwnedNif = true;
				} else if (own != FileOwnership::Missing) {
					toBackUp.emplace_back(targetNifs[i], relNifs[i]);
				}
			}
			// A .tri carries no marker, so it counts as ours only when it sits next to one of our NIFs.
			if (req.tri && !anyOwnedNif && std::filesystem::is_regular_file(targetTri, ec)) {
				toBackUp.emplace_back(targetTri, req.outputStem + ".tri");
			}
			for (const auto& [path, rel] : toBackUp) {
				if (!BackupFile(path, req.backupDir, rel, res.errorMessage)) {
					res.status = CommitStatus::BackupFailed;
					cleanupTemps();
					return res;
				}
			}
		}

		auto moveOrCopyWithRetry = [](const std::filesystem::path& tmp, const std::filesystem::path& finalPath, DWORD& outErr) -> bool {
			constexpr int kMaxMoveAttempts = 8;
			for (int attempt = 0; attempt < kMaxMoveAttempts; ++attempt) {
				if (::MoveFileExW(
						tmp.c_str(),
						finalPath.c_str(),
						MOVEFILE_REPLACE_EXISTING | MOVEFILE_COPY_ALLOWED | MOVEFILE_WRITE_THROUGH)) {
					return true;
				}
				outErr = ::GetLastError();
				if (outErr != ERROR_SHARING_VIOLATION && outErr != ERROR_ACCESS_DENIED) {
					break;
				}
				const int delayMs = (std::min)(200, 25 * (1 << (std::min)(attempt, 3)));
				std::this_thread::sleep_for(std::chrono::milliseconds(delayMs));
			}

			if (outErr == ERROR_ACCESS_DENIED || outErr == ERROR_NOT_SAME_DEVICE || outErr == ERROR_ALREADY_EXISTS) {
				const DWORD attrs = ::GetFileAttributesW(finalPath.c_str());
				if (attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_READONLY) != 0) {
					::SetFileAttributesW(finalPath.c_str(), attrs & ~FILE_ATTRIBUTE_READONLY);
				}

				for (int attempt = 0; attempt < 4; ++attempt) {
					if (::CopyFileW(tmp.c_str(), finalPath.c_str(), FALSE)) {
						::DeleteFileW(tmp.c_str());
						return true;
					}
					outErr = ::GetLastError();
					if (outErr != ERROR_SHARING_VIOLATION && outErr != ERROR_ACCESS_DENIED) {
						break;
					}
					std::this_thread::sleep_for(std::chrono::milliseconds(50));
				}
			}
			return false;
		};

		for (const auto& m : moves) {
			DWORD err = 0;
			if (!moveOrCopyWithRetry(m.tmp, m.finalPath, err)) {
				res.status = CommitStatus::AtomicMoveFailed;
				res.errorMessage = "MoveFileExW failed (err=" + std::to_string(err) + ") for: " + PathUtil::PathToUtf8(m.finalPath);
				cleanupTemps();
				return res;
			}
			res.committedRelPaths.push_back(m.relPath);
			res.committedFileStamps.push_back(StampFile(req.dataDir, m.relPath));
		}

		return res;
	}

	InstalledMeshCheck Writer::CompareInstalledMeshes(
		const BuildInMemoryResult& built,
		const std::filesystem::path& dataDir,
		const std::vector<std::string>& installedRelNifs)
	{
		InstalledMeshCheck out;
		constexpr float kMaxDelta = 0.01f;

		const auto differs = [&out](std::string why) {
			out.detail = std::move(why);
			out.fileStamps.clear();
			return out;
		};

		if (installedRelNifs.size() != (built.genWeights ? 2u : 1u)) {
			return differs("weight files are missing");
		}

		// Cheap checks first: most armor mods ship meshes without morphs.
		std::string relTri;
		for (const auto& rel : installedRelNifs) {
			const auto info = ReadLooseNifInfo(dataDir / PathUtil::Utf8Path(rel), built.hasTri);
			if (info.ownership != FileOwnership::Foreign) {
				return differs("not a player-built mesh");
			}
			if (built.hasTri) {
				const std::string thisTri = info.hasBodyTri ? PathUtil::NormalizeMeshRelPath(info.bodyTriPath) : std::string{};
				if (thisTri.empty() || (!relTri.empty() && relTri != thisTri)) {
					return differs("no morphs");
				}
				relTri = thisTri;
			}
			out.fileStamps.push_back(StampFile(dataDir, rel));
		}

		if (built.hasTri) {
			TriFile have;
			std::error_code ec;
			const auto triPath = dataDir / PathUtil::Utf8Path(relTri);
			if (!std::filesystem::is_regular_file(triPath, ec) || !have.Read(PathUtil::PathToUtf8(triPath))) {
				return differs("no .tri file");
			}
			TriFile want = built.tri;
			for (const auto& [shapeName, morphs] : want.GetMorphs()) {
				for (const auto& morph : morphs) {
					const auto other = have.GetMorph(shapeName, morph->name);
					if (!other || !HaveSameOffsets(*morph, *other, kMaxDelta) || !HaveSameOffsets(*other, *morph, kMaxDelta)) {
						return differs("slider '" + morph->name + "' is missing or different");
					}
				}
			}
			out.fileStamps.push_back(StampFile(dataDir, relTri));
		}

		for (std::size_t i = 0; i < installedRelNifs.size(); ++i) {
			const nifly::NifFile& want = (built.genWeights && i == 0) ? built.nifSmall : built.nifBig;
			nifly::NifFile have;
			try {
				std::ifstream in(dataDir / PathUtil::Utf8Path(installedRelNifs[i]), std::ios::in | std::ios::binary);
				if (!in.is_open() || have.Load(in) != 0 || !have.IsValid()) {
					return differs("unreadable NIF");
				}
			} catch (...) {
				return differs("unreadable NIF");
			}

			const auto wantShapes = want.GetShapes();
			if (wantShapes.size() != have.GetShapes().size()) {
				return differs("different number of shapes");
			}
			for (auto* wantShape : wantShapes) {
				const std::string name = wantShape->name.get();
				auto* haveShape = have.FindBlockByName<nifly::NiShape>(name);
				std::vector<nifly::Vector3> wantVerts;
				std::vector<nifly::Vector3> haveVerts;
				want.GetVertsForShape(wantShape, wantVerts);
				if (!haveShape || !have.GetVertsForShape(haveShape, haveVerts) ||
					!std::ranges::equal(wantVerts, haveVerts, [](const auto& a, const auto& b) {
						return a.DistanceTo(b) <= kMaxDelta;
					})) {
					return differs("shape '" + name + "' is missing or different");
				}
			}
		}

		out.matches = true;
		return out;
	}

	BodyMismatchResult Writer::CheckInstalledBodyMismatch(
		const std::filesystem::path& looseBodyNifPath,
		const BuildRequest& bodyReq)
	{
		BodyMismatchResult out;

		std::ifstream in(looseBodyNifPath, std::ios::in | std::ios::binary);
		if (!in.is_open()) {
			return out;
		}
		nifly::NifFile looseNif;
		try {
			if (looseNif.Load(in) != 0 || !looseNif.IsValid()) {
				return out;
			}
		} catch (...) {
			return out;
		}

		BuildRequest req = bodyReq;
		req.stampAutoSlideMarker = false;
		req.buildTriMorphs = false;
		auto built = BuildPipeline::BuildInMemory(req);
		if (built.status != BuildInMemoryResult::Status::Ok) {
			return out;
		}

		const std::string lowerPath = PathUtil::ToLowerAscii(PathUtil::PathToUtf8(looseBodyNifPath));
		const bool isLowWeight = built.genWeights &&
			lowerPath.size() >= 6 &&
			lowerPath.compare(lowerPath.size() - 6, 6, "_0.nif") == 0;
		const auto& builtNif = isLowWeight ? built.nifSmall : built.nifBig;
		float maxDelta = 0.0f;
		bool anyCompared = false;

		for (auto* looseShape : looseNif.GetShapes()) {
			auto* builtShape = builtNif.FindBlockByName<nifly::NiShape>(looseShape->name.get());
			if (!builtShape) {
				continue;
			}

			std::vector<nifly::Vector3> looseVerts;
			std::vector<nifly::Vector3> builtVerts;
			if (!looseNif.GetVertsForShape(looseShape, looseVerts) ||
				!builtNif.GetVertsForShape(builtShape, builtVerts)) {
				continue;
			}

			if (looseVerts.size() != builtVerts.size()) {
				out.mismatchDetected = true;
				out.maxDelta = std::numeric_limits<float>::infinity();
				out.detail = "vertex count differs on shape '" + looseShape->name.get() + "'";
				return out;
			}

			anyCompared = true;
			for (std::size_t i = 0; i < looseVerts.size(); ++i) {
				const float dx = looseVerts[i].x - builtVerts[i].x;
				const float dy = looseVerts[i].y - builtVerts[i].y;
				const float dz = looseVerts[i].z - builtVerts[i].z;
				const float dist = std::sqrt(dx * dx + dy * dy + dz * dz);
				maxDelta = (std::max)(maxDelta, dist);
			}
		}

		out.maxDelta = maxDelta;
		// Bodies from a mod's installer can be a little off from what its presets build today.
		if (anyCompared && maxDelta > 0.05f) {
			out.mismatchDetected = true;
			out.detail = "vertices differ by up to " + std::to_string(maxDelta);
		}
		return out;
	}
}
