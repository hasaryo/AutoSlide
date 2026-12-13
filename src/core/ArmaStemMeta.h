// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <cstdint>

namespace AutoSlide
{
	struct ArmaStemMeta
	{
		bool isFemale = false;
		bool isMale = false;
		bool is1stPersonOnly = true;
		bool isWorldModelOnly = true;
		bool isNpcRace = false;
		std::uint32_t slotMask = 0;
	};

	// Body, hands, forearms, feet, calves, and common modded torso/limb clothing/armor slots
	// (32=Body, 33=Hands, 34=Forearms, 37=Feet, 38=Calves, 46-49, 52-54, 56-60).
	// Excludes Head(30), Hair(31), Amulet(35), Ring(36), Shield(39), Tail(40), LongHair(41), Circlet(42), Ears(43).
	inline constexpr bool IsConformableBipedSlotMask(std::uint32_t slotMask) noexcept
	{
		constexpr std::uint32_t kConformableSlots =
			(1u << 2) | (1u << 3) | (1u << 4) | (1u << 7) | (1u << 8) |
			(1u << 16) | (1u << 17) | (1u << 18) | (1u << 19) |
			(1u << 22) | (1u << 23) | (1u << 24) |
			(1u << 26) | (1u << 27) | (1u << 28) | (1u << 29) | (1u << 30);
		return (slotMask & kConformableSlots) != 0;
	}

	// True for wigs and hair: worn only in Hair(31) and/or LongHair(41).
	inline constexpr bool IsHairOnlySlotMask(std::uint32_t slotMask) noexcept
	{
		constexpr std::uint32_t kHairSlots = (1u << 1) | (1u << 11);
		return slotMask != 0 && (slotMask & ~kHairSlots) == 0;
	}
}
