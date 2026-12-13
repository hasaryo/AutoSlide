// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "core/ProbeResult.h"

#include <string>

namespace AutoSlide
{
	enum class ArchiveConformReadStatus
	{
		NotFound,
		NotEligible,
		AlreadyMorphed,
		Eligible
	};

	class ResourceProbe
	{
	public:
		// Must be called on the main game thread (uses RE::BSResourceNiBinaryStream).
		static ProbeResult ProbeArchiveNif(const std::string& relNifPath);

		// Reads a BSA-archived NIF for auto-conform, filtering out non-SSE or unskinned NIFs
		// and NIFs that already carry a valid BODYTRI + .tri pair.
		static ArchiveConformReadStatus ReadArchiveNifForConform(
			const std::string& relNifPath,
			std::string& outBytes,
			ProbeResult* outProbe = nullptr);
	};
}
