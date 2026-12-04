#include "smartp/state_reader.h"

#include "smartp/log.h"
#include "smartp/platform.h"
#include "smartp/safe_call.h"

#include <algorithm>
#include <atomic>
#include <unordered_map>

namespace smartp {

namespace {

int ReadStageRound(void* stageController) {
    if (stageController != nullptr) {
        int32_t rawRound = 0;
        const auto* base = reinterpret_cast<const uint8_t*>(stageController);
        if (SafeReadObfuscatedInt16(base + verified_layout::kStageCurrentRoundOffset, rawRound) &&
            rawRound > 0) {
            return rawRound;
        }
    }
    return 1;
}

int ReadSinActionSpeed(void* sinAction, int unitFallbackSpeed, const GameBindings& bindings) {
    if (sinAction == nullptr) {
        return unitFallbackSpeed;
    }

    if (bindings.sinGetCurrentSpeed.IsValid() && bindings.sinGetCurrentSpeed.paramCount == 0) {
        int32_t spd = -1;
        if (SafeCall2<int32_t>(bindings.sinGetCurrentSpeed.methodPointer,
                               sinAction,
                               bindings.sinGetCurrentSpeed.methodInfo,
                               spd)) {
            if (spd < 0) {
                return -1;
            }
            return (spd >= 1000) ? (spd / 1000) : spd;
        }
    }

    int32_t modSpdFp = -1;
    if (SafeReadAt<int32_t>(sinAction, verified_layout::kSinModifiedSpeedOffset, modSpdFp) && modSpdFp > 0) {
        const int modSpd = (modSpdFp >= 1000) ? (modSpdFp / 1000) : modSpdFp;
        return (modSpd > unitFallbackSpeed) ? modSpd : unitFallbackSpeed;
    }

    return unitFallbackSpeed;
}

void* FindReferenceAllyUnit(const std::vector<void*>& units, const GameBindings& bindings) {
    for (void* unit : units) {
        if (unit == nullptr || !IsReadablePtr(unit, 0x90)) {
            continue;
        }
        int32_t assistFlag = 0;
        if (SafeReadAt<int32_t>(unit, verified_layout::kUnitAssistanceFlagOffset, assistFlag) &&
            assistFlag == verified_layout::kAssistanceFlagValue) {
            continue;
        }
        if (bindings.unitGetFaction.IsValid() && bindings.unitGetFaction.paramCount == 0) {
            int32_t faction = -1;
            if (SafeCall2<int32_t>(bindings.unitGetFaction.methodPointer,
                                   unit,
                                   bindings.unitGetFaction.methodInfo,
                                   faction) &&
                faction == 0) {
                return unit;
            }
        }
        if (bindings.unitGetOpponentFaction.IsValid() && bindings.unitGetOpponentFaction.paramCount == 0) {
            int32_t oppFaction = -1;
            if (SafeCall2<int32_t>(bindings.unitGetOpponentFaction.methodPointer,
                                   unit,
                                   bindings.unitGetOpponentFaction.methodInfo,
                                   oppFaction) &&
                oppFaction == 1) {
                return unit;
            }
        }
    }
    return units.empty() ? nullptr : units.front();
}

EncounterType ReadEncounterType(void* stageController, const GameBindings& bindings) {
    if (stageController != nullptr &&
        bindings.stageIsAbnormalityBattle.IsValid() &&
        bindings.stageIsAbnormalityBattle.paramCount == 0) {
        bool isAbnormality = false;
        if (SafeCall2<bool>(bindings.stageIsAbnormalityBattle.methodPointer,
                            stageController,
                            bindings.stageIsAbnormalityBattle.methodInfo,
                            isAbnormality)) {
            return isAbnormality ? EncounterType::AbnormalityFocused : EncounterType::Normal;
        }
    }
    return EncounterType::AbnormalityFocused;
}

}  // namespace

bool BuildTurnSnapshot(void* autoTargetMgr,
                       const GameBindings& bindings,
                       CaptureContext& outCtx) {
    outCtx = CaptureContext{};
    outCtx.gatePassed = true;
    outCtx.schemaBuildMode = false;

    // Step 1: Acquire StageController, SinManager, and BattleObjectManager via safe singleton access.
    outCtx.stageController = AcquireStageController(bindings);
    outCtx.sinManager = AcquireSinManager(bindings);
    void* bom = AcquireBattleObjectManager(bindings);
    outCtx.battleObjectManager = bom;

    // Step 2: Read SinManager._sortingSinActionList (+0x18) and alive BattleUnitModels.
    std::vector<void*> sortingSinActions;
    if (outCtx.sinManager != nullptr) {
        ReadSortingSinActionList(outCtx.sinManager, bindings, sortingSinActions);
    }

    std::vector<void*> rawUnits;
    if (bom != nullptr) {
        ReadAliveBattleUnits(bom, bindings, rawUnits);
    }

    // Fallback unit recovery from SinManager._sortingSinActionList if BOM returned empty.
    if (rawUnits.empty() && !sortingSinActions.empty()) {
        for (void* sinObj : sortingSinActions) {
            if (sinObj == nullptr || !IsReadablePtr(sinObj, bindings.offSinUnitModel + sizeof(void*))) {
                continue;
            }
            void* unitPtr = nullptr;
            if (SafeReadPtrAt(sinObj, bindings.offSinUnitModel, unitPtr) &&
                unitPtr != nullptr &&
                IsReadablePtr(unitPtr, 0x110) &&
                std::find(rawUnits.begin(), rawUnits.end(), unitPtr) == rawUnits.end()) {
                rawUnits.push_back(unitPtr);
            }
        }
        if (!rawUnits.empty()) {
            LogInfo("state", "BuildTurnSnapshot: recovered " + std::to_string(rawUnits.size()) +
                                 " unit(s) from SinManager._sortingSinActionList.");
        }
    }

    if (bom == nullptr && rawUnits.empty()) {
        outCtx.failureReason = "BattleObjectManager unavailable and SortingSinActionList empty";
        outCtx.statusUtf8 = u8"原版直通：未读到战斗管理器";
        LogWarn("state", "BuildTurnSnapshot: " + outCtx.failureReason + " -> fallback native");
        return false;
    }

    if (rawUnits.empty()) {
        outCtx.failureReason = "no alive units (bom=" +
                               std::string(bom != nullptr ? "ok" : "null") +
                               ", sortingSins=" + std::to_string(sortingSinActions.size()) + ")";
        outCtx.statusUtf8 = u8"原版直通：未读到存活单位";
        LogWarn("state", "BuildTurnSnapshot: " + outCtx.failureReason + " -> fallback native");
        return false;
    }

    // Group SinManager._sortingSinActionList entries by BattleUnitModel* so slot ordering
    // matches SinManager.SelectWithIdxs 1:1.
    std::unordered_map<const void*, std::vector<void*>> sinActionsByUnit;
    for (void* sinObj : sortingSinActions) {
        if (sinObj == nullptr || !IsReadablePtr(sinObj, 0x88)) {
            continue;
        }
        void* unitPtr = nullptr;
        if (SafeReadPtrAt(sinObj, bindings.offSinUnitModel, unitPtr) && unitPtr != nullptr) {
            sinActionsByUnit[unitPtr].push_back(sinObj);
        }
    }

    outCtx.snapshot.round = ReadStageRound(outCtx.stageController);
    outCtx.snapshot.encounterType = ReadEncounterType(outCtx.stageController, bindings);
    outCtx.snapshot.isSchemaBuildMode = false;
    outCtx.snapshot.hasBuffData = bindings.unitGetActivatedBuffModels.IsValid();
    outCtx.snapshot.hasAwakenData = bindings.skillCanUseSkill.IsValid() || bindings.skillIsSkillValid.IsValid();
    outCtx.snapshot.hasDeathPreventData = outCtx.snapshot.hasBuffData;

    void* refAlly = FindReferenceAllyUnit(rawUnits, bindings);
    int nextSlotId = 1;
    size_t buffReadAttempts = 0;
    size_t buffReadSuccessCount = 0;

    outCtx.snapshot.units.reserve(rawUnits.size());

    // Step 3: Build UnitViews and SlotViews for all alive units.
    for (size_t uIdx = 0; uIdx < rawUnits.size(); ++uIdx) {
        void* unitModel = rawUnits[uIdx];
        const uint64_t fallbackInstId = static_cast<uint64_t>(uIdx + 1);

        UnitView uv;
        if (!ReadBattleUnitView(unitModel, refAlly, fallbackInstId, bindings, uv)) {
            continue;
        }

        // Read unit buffs via BattleUnitModel.GetActivatedBuffModels() + BuffModel._buffData.id
        ++buffReadAttempts;
        if (ReadUnitBuffs(unitModel, bindings, uv.buffs)) {
            ++buffReadSuccessCount;
            uv.cocoonPassiveConsumed =
                uv.HasActiveBuff("RougeIshmaelCocoon") || uv.HasActiveBuff("RougeIshmaelEclose");
        }

        // Fallback unit-level skill list (for enemy slots or if currentSinList is empty).
        std::vector<SkillView> unitFallbackSkills;
        std::vector<void*> unitFallbackRawSkills;
        int unitFallbackDefIdx = -1;
        void* unitFallbackDefModel = nullptr;
        ReadUnitSkills(unitModel, bindings, unitFallbackSkills, unitFallbackDefIdx,
                       unitFallbackRawSkills, unitFallbackDefModel);

        // Prefer SinManager._sortingSinActionList (+0x18) entries for this unit (exact SelectWithIdxs order),
        // falling back to BattleUnitModel._actionSlotDetail (+0x98) -> +0x20.
        std::vector<void*> sinActions;
        auto itSorting = sinActionsByUnit.find(unitModel);
        if (itSorting != sinActionsByUnit.end() && !itSorting->second.empty()) {
            sinActions = itSorting->second;
        } else {
            ReadUnitSinActionModels(unitModel, bindings, sinActions);
        }

        for (size_t sIdx = 0; sIdx < sinActions.size(); ++sIdx) {
            void* sinObj = sinActions[sIdx];
            if (sinObj == nullptr || !IsReadablePtr(sinObj, 0x88)) {
                continue;
            }

            const int slotId = nextSlotId++;

            SlotView sv;
            sv.slotId = slotId;
            sv.ownerInstanceId = uv.instanceId;
            sv.ownerPersonalityId = uv.personalityId;
            sv.isAlly = uv.isAlly;
            sv.speed = ReadSinActionSpeed(sinObj, uv.speed, bindings);

            RuntimeSlotHandle handle;
            handle.slotId = slotId;
            handle.ownerInstanceId = uv.instanceId;
            handle.ownerPersonalityId = uv.personalityId;
            handle.isAlly = uv.isAlly;
            handle.slotIndexInUnit = static_cast<int>(sIdx);
            handle.sinActionModel = sinObj;
            handle.unitModel = unitModel;

            // For ally slots, read per-slot UnitSinModels from SinActionModel.currentSinList (+0x40)
            // and _keptDefenseSin (+0x20), because SinActionModel.SelectSin requires UnitSinModel*!
            if (uv.isAlly && !uv.isAssistance) {
                if (!ReadSinActionSkills(sinObj,
                                         unitModel,
                                         bindings,
                                         sv.availableSkills,
                                         sv.equippedDefenseSkillIndex,
                                         handle.availableSkillModels,
                                         handle.availableUnitSins,
                                         handle.defenseSkillModel,
                                         handle.keptDefenseUnitSin)) {
                    sv.availableSkills = unitFallbackSkills;
                    sv.equippedDefenseSkillIndex = unitFallbackDefIdx;
                    handle.availableSkillModels = unitFallbackRawSkills;
                    handle.defenseSkillModel = unitFallbackDefModel;
                }
            } else {
                sv.availableSkills = unitFallbackSkills;
                sv.equippedDefenseSkillIndex = unitFallbackDefIdx;
                handle.availableSkillModels = unitFallbackRawSkills;
                handle.defenseSkillModel = unitFallbackDefModel;
            }

            // Read SinActionModel._actionSlot (+0x68) and _currentBattleAction (+0x70)
            if (bindings.sinGetActionSlot.IsValid() && bindings.sinGetActionSlot.paramCount == 0) {
                SafeCall2<void*>(bindings.sinGetActionSlot.methodPointer,
                                 sinObj,
                                 bindings.sinGetActionSlot.methodInfo,
                                 handle.actionSlot);
            }
            if (handle.actionSlot == nullptr) {
                SafeReadPtrAt(sinObj, bindings.offSinActionSlot, handle.actionSlot);
            }

            if (bindings.sinGetCurrentBattleAction.IsValid() &&
                bindings.sinGetCurrentBattleAction.paramCount == 0) {
                SafeCall2<void*>(bindings.sinGetCurrentBattleAction.methodPointer,
                                 sinObj,
                                 bindings.sinGetCurrentBattleAction.methodInfo,
                                 handle.currentBattleAction);
            }
            if (handle.currentBattleAction == nullptr) {
                SafeReadPtrAt(sinObj, bindings.offSinCurrentBattleAction, handle.currentBattleAction);
            }

            if (uv.isAlly && !uv.isAssistance) {
                handle.sideOrdinal = static_cast<int>(outCtx.mySlotHandles.size());
                outCtx.snapshot.mySlots.push_back(std::move(sv));
                outCtx.mySlotHandles.push_back(std::move(handle));
            } else if (!uv.isAlly) {
                handle.sideOrdinal = static_cast<int>(outCtx.enemySlotHandles.size());
                outCtx.snapshot.enemySlots.push_back(std::move(sv));
                outCtx.enemySlotHandles.push_back(std::move(handle));
            }
        }

        outCtx.snapshot.units.push_back(std::move(uv));
    }

    outCtx.snapshot.hasBuffData =
        (buffReadAttempts > 0) && (buffReadSuccessCount == buffReadAttempts);
    outCtx.snapshot.hasDeathPreventData = outCtx.snapshot.hasBuffData;

    // 计算当前仪表盘槽位顺序下的嫉妒共鸣与最长连续嫉妒完全共鸣（用于中指系守备转三技）。
    {
        int totalEnvy = 0;
        int curRun = 0;
        int maxRun = 0;
        for (const auto& sl : outCtx.snapshot.mySlots) {
            bool hasEnvy = false;
            for (const auto& sk : sl.availableSkills) {
                if (sk.usable && sk.sinAffinity == "ENVY") {
                    hasEnvy = true;
                    break;
                }
            }
            if (hasEnvy) {
                ++totalEnvy;
                ++curRun;
                if (curRun > maxRun) {
                    maxRun = curRun;
                }
            } else {
                curRun = 0;
            }
        }
        outCtx.snapshot.envyResonanceCount = totalEnvy;
        outCtx.snapshot.envyAbsoluteResonanceTotal = maxRun;
    }

    // Step 4: Build enemy intent & threatIndex reverse map.
    ReadEnemyIntentsAndThreatIndex(bindings, outCtx);

    // Step 5: Data-quality gate. Clash DP requires real skill power + coin data.
    // Also require UnitSinModel* handles for every ally attack option so apply.cpp never guesses.
    for (size_t i = 0; i < outCtx.snapshot.mySlots.size(); ++i) {
        const SlotView& slot = outCtx.snapshot.mySlots[i];
        const RuntimeSlotHandle& handle = outCtx.mySlotHandles[i];
        for (size_t k = 0; k < slot.availableSkills.size(); ++k) {
            const SkillView& sk = slot.availableSkills[k];
            if (sk.IsAttack() && sk.basePower == 0 && sk.coins.empty()) {
                outCtx.failureReason = "ally attack skill " + std::to_string(sk.id) + " has no power/coin data";
                outCtx.statusUtf8 = u8"原版直通：技能威力/硬币数据缺失";
                LogWarn("state", "BuildTurnSnapshot: " + outCtx.failureReason + " -> fallback native");
                outCtx.valid = false;
                return false;
            }
            if (sk.IsAttack() &&
                (k >= handle.availableUnitSins.size() || handle.availableUnitSins[k] == nullptr)) {
                outCtx.failureReason = "missing UnitSinModel handle for slot#" + std::to_string(slot.slotId);
                outCtx.statusUtf8 = u8"原版直通：卡槽控制句柄缺失";
                LogWarn("state", "BuildTurnSnapshot: " + outCtx.failureReason + " -> fallback native");
                outCtx.valid = false;
                return false;
            }
        }
    }

    (void)autoTargetMgr;
    if (outCtx.snapshot.mySlots.empty()) {
        outCtx.failureReason = "mySlots=0 (units=" + std::to_string(outCtx.snapshot.units.size()) +
                               ", enemySlots=" + std::to_string(outCtx.snapshot.enemySlots.size()) +
                               ", sortingSins=" + std::to_string(sortingSinActions.size()) + ")";
        outCtx.statusUtf8 = u8"原版直通：未读到己方行动槽";
        LogWarn("state", "BuildTurnSnapshot: " + outCtx.failureReason + " -> fallback native");
        outCtx.valid = false;
        return false;
    }

    outCtx.valid = true;
    return true;
}

}  // namespace smartp
