// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

namespace AutoSlide::SkeeBridge
{
	// Attempts to acquire SKEE IBodyMorphInterface via "skee" target, falling back to broadcast (nullptr) for skeevr.dll.
	bool TryAcquire();

	bool IsAvailable();

	// Calls IBodyMorphInterface::ClearMorphCache() once if replacedAnyTri is true and interface is available.
	void ClearMorphCacheIfNeeded(bool replacedAnyTri);
}
