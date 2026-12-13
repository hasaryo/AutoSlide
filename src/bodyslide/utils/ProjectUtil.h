/*
BodySlide and Outfit Studio
See the included LICENSE file
*/
// Modified 2026-12-09 for AutoSlide (headless C++23 port, GPL-3.0-or-later).

#pragma once

#include <string>

namespace ProjectUtil {
	void SetProjectPath(std::string path);
	std::string GetProjectPath();
} // namespace ProjectUtil
