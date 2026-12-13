// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <filesystem>
#include <string>

namespace AutoSlide::OutputMount
{
	// Must be called on Skyrim's main thread (e.g. post-BSA-probe / PreLoadGame).
	// Idempotent once mounted. Returns true if BSResourceNiBinaryStream verified reading
	// a temporary probe file inside outputDir.
	bool EnsureMounted(const std::filesystem::path& outputDir);

	// Must be called on Skyrim's main thread after at least one AutoSlide-marked NIF
	// (ideally one that also exists loose in Data\) has been written to outputDir.
	// Verifies BSResource resolves sampleRelNifPath with expectedFingerprint rather than
	// the older Data\ copy; if priority 0xFFFFFFFF lost to Data\, registers at priority 0
	// and re-verifies. Idempotent once verified.
	void VerifyOverridesData(
		const std::string& sampleRelNifPath,
		const std::string& expectedFingerprint);

	bool IsMounted() noexcept;
	bool IsOverrideVerified() noexcept;
}
