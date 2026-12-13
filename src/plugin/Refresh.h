// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "ArmaIndex.h"

#include <string>
#include <vector>

namespace AutoSlide::Refresh
{
	// Enqueues a main-thread task to refresh loaded actors wearing any ARMA associated with builtStems.
	void QueueActorsForBuiltStems(
		const ArmaIndexData& armaIndex,
		const std::vector<std::string>& builtStems,
		bool replacedAnyTri);
}
