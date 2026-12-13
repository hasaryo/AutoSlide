// SPDX-License-Identifier: GPL-3.0-or-later
#include "Refresh.h"
#include "Settings.h"
#include "SkeeBridge.h"
#include "core/PathUtil.h"

#include <unordered_set>

namespace AutoSlide::Refresh
{
	void QueueActorsForBuiltStems(
		const ArmaIndexData& armaIndex,
		const std::vector<std::string>& builtStems,
		bool replacedAnyTri)
	{
		if (!Settings::RefreshLoadedActors() && !replacedAnyTri) {
			return;
		}

		std::unordered_set<RE::FormID> affectedArmas;
		for (const auto& stem : builtStems) {
			auto it = armaIndex.stemToArmaFormIds.find(PathUtil::ExtractMeshStem(stem));
			if (it != armaIndex.stemToArmaFormIds.end()) {
				for (RE::FormID id : it->second) {
					affectedArmas.insert(id);
				}
			}
		}

		const bool doActorRefresh = Settings::RefreshLoadedActors() && !affectedArmas.empty();
		if (!doActorRefresh && !replacedAnyTri) {
			return;
		}

		auto* taskIfc = SKSE::GetTaskInterface();
		if (!taskIfc) {
			return;
		}

		taskIfc->AddTask([affectedArmas = std::move(affectedArmas), doActorRefresh, replacedAnyTri]() {
			SkeeBridge::ClearMorphCacheIfNeeded(replacedAnyTri);

			if (!doActorRefresh) {
				return;
			}

			std::vector<RE::ActorHandle> handles;
			auto checkActor = [&](RE::Actor* actor) {
				if (!actor || !actor->Is3DLoaded()) {
					return;
				}
				const auto biped = actor->GetBiped();
				if (!biped) {
					return;
				}
				for (std::uint32_t i = 0; i < RE::BIPED_OBJECTS::kTotal; ++i) {
					auto* addon = biped->objects[i].addon;
					if (addon && affectedArmas.contains(addon->GetFormID())) {
						handles.push_back(actor->GetHandle());
						return;
					}
				}
			};

			if (auto* player = RE::PlayerCharacter::GetSingleton()) {
				checkActor(player);
			}
			if (auto* procLists = RE::ProcessLists::GetSingleton()) {
				procLists->ForEachHighActor([&](RE::Actor* actor) {
					if (actor && !actor->IsPlayerRef()) {
						checkActor(actor);
					}
					return RE::BSContainer::ForEachResult::kContinue;
				});
			}

			for (const auto& handle : handles) {
				if (auto actor = handle.get(); actor && actor->Is3DLoaded()) {
					actor->Update3DModel();
				}
			}

			if (!handles.empty()) {
				logs::info("Refreshed 3D models for {} loaded actor(s) after late build", handles.size());
			}
		});
	}
}
