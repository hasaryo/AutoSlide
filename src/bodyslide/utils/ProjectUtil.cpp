/*
BodySlide and Outfit Studio
See the included LICENSE file
*/
// Modified 2026-12-09 for AutoSlide (headless C++23 port, GPL-3.0-or-later).

#include "ProjectUtil.h"

#include <mutex>

namespace {
std::mutex g_projectPathMutex;
std::string g_projectPath;
} // namespace

void ProjectUtil::SetProjectPath(std::string path) {
	std::lock_guard<std::mutex> lock(g_projectPathMutex);
	g_projectPath = std::move(path);
}

std::string ProjectUtil::GetProjectPath() {
	std::lock_guard<std::mutex> lock(g_projectPathMutex);
	return g_projectPath;
}
