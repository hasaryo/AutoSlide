// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "bodyslide/BuildPipeline.h"
#include "core/Manifest.h"

#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace AutoSlide
{
	enum class OutputNifLayout
	{
		GenWeights,
		SingleNoSuffix,
		SingleZeroOnly,
		SingleOneOnly
	};

	enum class FileOwnership
	{
		Missing,
		Owned,
		Foreign,
		Corrupt
	};

	struct OwnershipInfo
	{
		FileOwnership ownership = FileOwnership::Missing;
		std::string fingerprint;
		bool presetBaked = false;
		bool hasBodyTri = false;
		std::string bodyTriPath;
	};

	struct NifQuickMeta
	{
		bool valid = false;
		bool hasAutoSlideMarker = false;
		std::string autoSlideFingerprint;
		bool presetBaked = false;
		bool hasBodyTri = false;
		std::string bodyTriPath;
	};

	struct CommitRequest
	{
		std::filesystem::path dataDir;
		std::string outputStem;  // relative to Data\, e.g. "meshes\armor\iron\cuirass"
		bool genWeights = false;
		std::optional<OutputNifLayout> explicitLayout;
		bool allowForeignOverwrite = false;
		// When set, any file that AutoSlide did not write is copied here before being replaced.
		std::filesystem::path backupDir;

		nifly::NifFile* nifBig = nullptr;
		nifly::NifFile* nifSmall = nullptr;
		TriFile* tri = nullptr;
	};

	enum class CommitStatus
	{
		Ok,
		ForeignFileProtected,
		BackupFailed,
		DirectoryCreateFailed,
		TempWriteFailed,
		AtomicMoveFailed
	};

	struct CommitResult
	{
		CommitStatus status = CommitStatus::Ok;
		std::string errorMessage;
		std::vector<std::string> committedRelPaths;
		std::vector<ManifestFileStamp> committedFileStamps;
	};

	struct InstalledMeshCheck
	{
		bool matches = false;
		std::string detail;                         // why it does not match
		std::vector<ManifestFileStamp> fileStamps;  // the installed files, when they match
	};

	struct BodyMismatchResult
	{
		bool mismatchDetected = false;
		float maxDelta = 0.0f;
		std::string detail;
	};

	class Writer
	{
	public:
		// NIF paths for a stem, relative to Data\. GenWeights yields { _0, _1 }.
		static std::vector<std::string> NifRelPaths(const std::string& outputStem, OutputNifLayout layout);

		static NifQuickMeta InspectNifStream(std::istream& in, bool needAutoSlide, bool needBodyTri);

		static OwnershipInfo ReadLooseNifInfo(const std::filesystem::path& nifPath, bool checkBodyTri);

		static OwnershipInfo ReadAutoSlideMarker(const std::filesystem::path& nifPath);

		static std::size_t CleanupStaleTempFiles(const std::vector<std::filesystem::path>& dirs);

		static ManifestFileStamp StampFile(const std::filesystem::path& baseDir, const std::string& relPath);

		static bool BackupFile(
			const std::filesystem::path& source,
			const std::filesystem::path& backupDir,
			const std::string& relPath,
			std::string& outError);

		static bool BackupBytes(
			const std::string& bytes,
			const std::filesystem::path& backupDir,
			const std::string& relPath,
			std::string& outError);

		static CommitResult CommitUnit(const CommitRequest& req);

		// Checks whether the player's own loose meshes already have the shape and morphs of `built`,
		// in which case writing it would change nothing in game.
		static InstalledMeshCheck CompareInstalledMeshes(
			const BuildInMemoryResult& built,
			const std::filesystem::path& dataDir,
			const std::vector<std::string>& installedRelNifs);

		// Compares the player's own body mesh with what bodyReq would build.
		static BodyMismatchResult CheckInstalledBodyMismatch(
			const std::filesystem::path& looseBodyNifPath,
			const BuildRequest& bodyReq);
	};
}
