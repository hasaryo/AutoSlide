// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <string>

class SliderData;

namespace AutoSlide
{
	// The value in percent that a slider has at each weight when no preset sets it.
	struct SliderDefault
	{
		std::string name;
		float small = 0.0f;
		float big = 0.0f;
		bool inverted = false;
	};

	// False for zaps, UV and clamp sliders, check boxes, and the hidden sliders that a project needs to work.
	bool ChangesShape(const SliderData& slider);
}
