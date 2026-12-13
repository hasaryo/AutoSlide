// SPDX-License-Identifier: GPL-3.0-or-later
#include "ArmaIndex.h"
#include "core/PathUtil.h"

namespace AutoSlide
{
	ArmaIndexData ArmaIndex::Build(bool includeWorldModels)
	{
		ArmaIndexData data;

		auto* dataHandler = RE::TESDataHandler::GetSingleton();
		if (!dataHandler) {
			logs::warn("ArmaIndex::Build: TESDataHandler is null");
			return data;
		}

		auto addModel = [&](const char* modelPath, RE::FormID armaFormId) {
			if (!modelPath || modelPath[0] == '\0') {
				return;
			}
			const std::string stem = PathUtil::ExtractMeshStem(modelPath);
			if (stem.empty()) {
				return;
			}
			data.referencedStems.insert(stem);
			if (armaFormId != 0) {
				auto& vec = data.stemToArmaFormIds[stem];
				if (std::find(vec.begin(), vec.end(), armaFormId) == vec.end()) {
					vec.push_back(armaFormId);
				}
			}
		};

		auto isNpcRaceFn = [](const RE::TESRace* r) -> bool {
			if (!r) {
				return false;
			}
			if (r->GetFormID() == 0x00000019) {  // DefaultRace
				return true;
			}
			if (r->data.flags.any(RE::RACE_DATA::Flag::kPlayable)) {
				return true;
			}
			return r->HasKeywordString("ActorTypeNPC");
		};

		const auto& armas = dataHandler->GetFormArray<RE::TESObjectARMA>();
		data.armaCount = armas.size();
		for (auto* arma : armas) {
			if (!arma) {
				continue;
			}
			const RE::FormID id = arma->GetFormID();
			const std::uint32_t slotMask = arma->GetSlotMask().underlying();
			bool armaIsNpc = isNpcRaceFn(arma->race);
			if (!armaIsNpc) {
				for (auto* addRace : arma->additionalRaces) {
					if (isNpcRaceFn(addRace)) {
						armaIsNpc = true;
						break;
					}
				}
			}

			for (std::uint32_t sex = 0; sex < RE::SEXES::kTotal; ++sex) {
				const char* m3 = arma->bipedModels[sex].GetModel();
				addModel(m3, id);
				if (m3 && m3[0] != '\0') {
					const std::string stem = PathUtil::ExtractMeshStem(m3);
					if (!stem.empty()) {
						auto& meta = data.stemMeta[stem];
						if (sex == RE::SEXES::kFemale) {
							meta.isFemale = true;
						} else if (sex == RE::SEXES::kMale) {
							meta.isMale = true;
						}
						meta.isWorldModelOnly = false;
						meta.is1stPersonOnly = false;
						if (armaIsNpc) {
							meta.isNpcRace = true;
						}
						meta.slotMask |= slotMask;
					}
				}

				const char* m1 = arma->bipedModel1stPersons[sex].GetModel();
				addModel(m1, id);
				if (m1 && m1[0] != '\0') {
					const std::string stem = PathUtil::ExtractMeshStem(m1);
					if (!stem.empty()) {
						auto& meta = data.stemMeta[stem];
						if (sex == RE::SEXES::kFemale) {
							meta.isFemale = true;
						} else if (sex == RE::SEXES::kMale) {
							meta.isMale = true;
						}
						meta.isWorldModelOnly = false;
						if (armaIsNpc) {
							meta.isNpcRace = true;
						}
						meta.slotMask |= slotMask;
					}
				}
			}
		}

		if (includeWorldModels) {
			const auto& armos = dataHandler->GetFormArray<RE::TESObjectARMO>();
			data.armoCount = armos.size();
			for (auto* armo : armos) {
				if (!armo) {
					continue;
				}
				for (std::uint32_t sex = 0; sex < RE::TESBipedModelForm::Sexes::kTotal; ++sex) {
					const char* worldModel = armo->worldModels[sex].GetModel();
					if (!worldModel || worldModel[0] == '\0') {
						continue;
					}
					const std::string stem = PathUtil::ExtractMeshStem(worldModel);
					if (stem.empty()) {
						continue;
					}
					data.referencedStems.insert(stem);
					auto& meta = data.stemMeta[stem];
					if (sex == RE::TESBipedModelForm::Sexes::kFemale) {
						meta.isFemale = true;
					} else if (sex == RE::TESBipedModelForm::Sexes::kMale) {
						meta.isMale = true;
					}
					for (auto* arma : armo->armorAddons) {
						if (arma) {
							auto& vec = data.stemToArmaFormIds[stem];
							const RE::FormID aid = arma->GetFormID();
							if (std::find(vec.begin(), vec.end(), aid) == vec.end()) {
								vec.push_back(aid);
							}
						}
					}
				}
			}
		}

		logs::info(
			"ArmaIndex built: {} ARMA(s), {} ARMO(s) -> {} unique referenced mesh stem(s)",
			data.armaCount,
			data.armoCount,
			data.referencedStems.size());
		return data;
	}
}
