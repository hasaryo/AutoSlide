// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <string>

namespace AutoSlide
{
	struct ProbeResult
	{
		bool existsInVfs = false;
		bool hasBodyTri = false;
		std::string bodyTriPath;
		bool hasTriFile = false;
	};
}
