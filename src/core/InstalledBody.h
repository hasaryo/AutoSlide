// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "core/Catalog.h"
#include "core/Manifest.h"

#include <filesystem>
#include <string>

namespace AutoSlide
{
	// Finds out what the body mesh in Data\ was made from, by building the installed BodySlide sets in
	// memory and comparing. Body mods let people choose a ready-made body in their installer (CBBE: slim,
	// curvy or vanilla, with or without underwear), others built one in BodySlide. Either way armor has
	// to fit that body, and AutoSlide must not turn it into a different one.
	// findPreset = false only looks for the set, and notices zeroed sliders. Each preset takes about 0.1 s.
	InstalledBody InspectInstalledBody(
		const Catalog& catalog,
		const Manifest& manifest,
		const std::filesystem::path& dataDir,
		const std::filesystem::path& projectPath,
		const std::string& bodyStem,
		bool findPreset);
}
