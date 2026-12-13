// SPDX-License-Identifier: GPL-3.0-or-later
#include "SkeeBridge.h"
#include "SKEE.h"

#include <atomic>

namespace AutoSlide::SkeeBridge
{
	namespace
	{
		std::atomic<SKEE::IBodyMorphInterface*> g_morphInterface{ nullptr };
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

		g_morphInterface.store(iface, std::memory_order_release);
		logs::info("Acquired RaceMenu SKEE BodyMorph interface v{}", iface->GetVersion());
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

		const std::size_t cleared = iface->ClearMorphCache();
		logs::info("Called SKEE IBodyMorphInterface::ClearMorphCache() (freed={})", cleared);
	}
}
