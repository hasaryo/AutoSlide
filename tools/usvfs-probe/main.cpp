// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/PathUtil.h"
#include "core/Writer.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>

#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>

using namespace AutoSlide;

int main(int argc, char** argv)
{
	std::filesystem::path probeDir = std::filesystem::temp_directory_path() / "autoslide-usvfs-probe";
	for (int i = 1; i < argc; ++i) {
		const std::string arg = argv[i];
		if ((arg == "--dir" || arg == "-d") && i + 1 < argc) {
			probeDir = PathUtil::Utf8Path(argv[++i]);
		}
	}

	std::cout << "[INFO] USVFS atomic-write probe directory: " << PathUtil::PathToUtf8(probeDir) << "\n";

	std::error_code ec;
	std::filesystem::create_directories(probeDir, ec);
	if (ec) {
		std::cerr << "[FAIL] create_directories failed: " << ec.message() << "\n";
		return 1;
	}

	// 1. Stale *.autoslide.tmp cleanup
	const auto staleTmp = probeDir / "stale.nif.autoslide.tmp";
	{
		std::ofstream out(staleTmp, std::ios::binary);
		out << "stale";
	}
	const std::size_t cleaned = Writer::CleanupStaleTempFiles({ probeDir });
	if (cleaned == 0 || std::filesystem::exists(staleTmp, ec)) {
		std::cerr << "[FAIL] CleanupStaleTempFiles did not remove stale.nif.autoslide.tmp\n";
		return 1;
	}
	std::cout << "[PASS] Stale temp cleanup removed " << cleaned << " file(s)\n";

	// 2. Atomic create + replace via *.autoslide.tmp + MoveFileExW
	const auto targetFile = probeDir / "probe_output.bin";
	const auto tmpFile = probeDir / "probe_output.bin.autoslide.tmp";
	std::filesystem::remove(targetFile, ec);
	std::filesystem::remove(tmpFile, ec);

	auto atomicWriteAndVerify = [&](const std::string& payload, const char* label) -> bool {
		{
			std::ofstream out(tmpFile, std::ios::binary | std::ios::trunc);
			if (!out.is_open()) {
				std::cerr << "[FAIL] " << label << ": failed to open temp file\n";
				return false;
			}
			out.write(payload.data(), static_cast<std::streamsize>(payload.size()));
			out.flush();
			if (!out.good()) {
				std::cerr << "[FAIL] " << label << ": stream write failed\n";
				return false;
			}
		}

		if (!::MoveFileExW(
				tmpFile.c_str(),
				targetFile.c_str(),
				MOVEFILE_REPLACE_EXISTING | MOVEFILE_COPY_ALLOWED | MOVEFILE_WRITE_THROUGH)) {
			std::cerr << "[FAIL] " << label << ": MoveFileExW failed (err=" << ::GetLastError() << ")\n";
			return false;
		}

		std::ifstream in(targetFile, std::ios::binary);
		std::string readback((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
		if (readback != payload) {
			std::cerr << "[FAIL] " << label << ": readback mismatch\n";
			return false;
		}
		std::cout << "[PASS] " << label << " (" << payload.size() << " bytes)\n";
		return true;
	};

	const bool ok1 = atomicWriteAndVerify("AUTOSLIDE_PROBE_V1", "Atomic new file creation");
	const bool ok2 = atomicWriteAndVerify("AUTOSLIDE_PROBE_V2_REPLACED", "Atomic existing file replacement");

	std::filesystem::remove(targetFile, ec);
	std::filesystem::remove(tmpFile, ec);

	return (ok1 && ok2) ? 0 : 1;
}
