// SPDX-License-Identifier: GPL-3.0-or-later
#include "SkeeBridge.h"
#include "SKEE.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>

#include <atomic>

namespace AutoSlide::SkeeBridge
{
	namespace
	{
		std::atomic<SKEE::IBodyMorphInterface*> g_morphInterface{ nullptr };
		std::atomic<bool> g_hasClearMorphCache{ false };

		// MSVC vtable slot of IBodyMorphInterface::ClearMorphCache in SKEE.h: the destructor,
		// GetVersion, Revert, then the 21 body-morph methods declared before it. Keep in step with SKEE.h.
		constexpr std::size_t kClearMorphCacheSlot = 24;

		bool IsExecutable(const void* address)
		{
			MEMORY_BASIC_INFORMATION info{};
			if (!address || ::VirtualQuery(address, &info, sizeof(info)) == 0 || info.State != MEM_COMMIT) {
				return false;
			}
			constexpr DWORD kExecute = PAGE_EXECUTE | PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY;
			return (info.Protect & kExecute) != 0;
		}

		// RaceMenu VR (skeevr.dll) and RaceMenu SE before 0.4.14 also report BodyMorph interface v4,
		// but their vtable ends at VisitActors: calling ClearMorphCache there jumps into data and crashes.
		bool HasClearMorphCache(SKEE::IBodyMorphInterface* iface)
		{
			if (REL::Module::IsVR()) {
				return false;
			}
			const auto* vtable = *reinterpret_cast<void* const* const*>(iface);
			return IsExecutable(vtable[kClearMorphCacheSlot]);
		}
	}

	bool TryAcquire()
	{
		if (g_morphInterface.load(std::memory_order_acquire) != nullptr) {
			return true;
		}

		const auto* messaging = SKSE::GetMessagingInterface();
		if (!messaging) {
			return false;
		}

		SKEE::InterfaceExchangeMessage msg;
		messaging->Dispatch(
			SKEE::InterfaceExchangeMessage::kExchangeInterface,
			&msg,
			sizeof(SKEE::InterfaceExchangeMessage*),
			"skee");

		if (!msg.interfaceMap) {
			// Broadcast fallback for skeevr.dll in Skyrim VR
			messaging->Dispatch(
				SKEE::InterfaceExchangeMessage::kExchangeInterface,
				&msg,
				sizeof(SKEE::InterfaceExchangeMessage*),
				nullptr);
		}

		if (!msg.interfaceMap) {
			return false;
		}

		auto* iface = static_cast<SKEE::IBodyMorphInterface*>(msg.interfaceMap->QueryInterface("BodyMorph"));
		if (!iface || iface->GetVersion() == 0) {
			return false;
		}

		const bool hasClearMorphCache = HasClearMorphCache(iface);
		g_hasClearMorphCache.store(hasClearMorphCache, std::memory_order_relaxed);
		g_morphInterface.store(iface, std::memory_order_release);
		logs::info("Acquired RaceMenu SKEE BodyMorph interface v{}", iface->GetVersion());
		if (!hasClearMorphCache) {
			logs::info("This RaceMenu build has no ClearMorphCache(); a rebuilt .tri may only take effect after restarting the game");
		}
		return true;
	}

	bool IsAvailable()
	{
		return g_morphInterface.load(std::memory_order_acquire) != nullptr;
	}

	void ClearMorphCacheIfNeeded(bool replacedAnyTri)
	{
		if (!replacedAnyTri) {
			return;
		}

		auto* iface = g_morphInterface.load(std::memory_order_acquire);
		if (!iface) {
			logs::warn("Replaced existing .tri file(s), but SKEE BodyMorph interface is unavailable; cannot ClearMorphCache()");
			return;
		}
		if (!g_hasClearMorphCache.load(std::memory_order_relaxed)) {
			return;
		}

		const std::size_t cleared = iface->ClearMorphCache();
		logs::info("Called SKEE IBodyMorphInterface::ClearMorphCache() (freed={})", cleared);
	}
}
