// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "core/Scheduler.h"

#include <chrono>
#include <cstddef>
#include <functional>
#include <string>

namespace AutoSlide::LoadGate
{
	struct PreBuildStatus
	{
		bool ready = true;
		std::size_t completed = 0;  // any change counts as progress
		std::size_t total = 0;
		std::wstring statusText;
	};

	using PreBuildStepFn = std::function<PreBuildStatus(std::chrono::milliseconds budget)>;

	// Waits for pending pre-build work and for all units up to kLastGatedPriority in 50ms slices while
	// pumping Win32 messages, showing a lightweight native Win32 progress window if wait exceeds
	// fProgressWindowDelaySec. Gives up only after fGateTimeoutSec without any progress.
	// Must be called on the main thread (kPreLoadGame / kNewGame).
	void Wait(Scheduler& scheduler, const PreBuildStepFn& stepPreBuild = {});
}
