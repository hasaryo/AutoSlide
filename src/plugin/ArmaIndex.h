// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "core/ArmaStemMeta.h"

#include <unordered_map>
#include <unordered_set>
#include <string>
#include <vector>

namespace AutoSlide
{
	struct ArmaIndexData
	{
		std::unordered_set<std::string> referencedStems;
		std::unordered_map<std::string, std::vector<RE::FormID>> stemToArmaFormIds;
		std::unordered_map<std::string, ArmaStemMeta> stemMeta;
		std::size_t armaCount = 0;
		std::size_t armoCount = 0;
	};

	class ArmaIndex
	{
	public:
		// Must be called on the main game thread after kDataLoaded.
		static ArmaIndexData Build(bool includeWorldModels);
	};
}
