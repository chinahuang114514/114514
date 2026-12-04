#include "smartp/state_reader.h"

#include "smartp/diag.h"
#include "smartp/keyword_reader.h"

#include "smartp/platform.h"
#include "smartp/safe_call.h"

namespace smartp {

namespace {

// Verified TD[20095] DEFENSE_TYPE:
// NONE=0, GUARD=1, EVADE=2, COUNTER=3, ATTACK=4, NON_ACTION=5
DefenseType MapDefenseTypeCode(int32_t code) noexcept {
    switch (code) {
        case verified_layout::kDefenseTypeGuard:   return DefenseType::Guard;
        case verified_layout::kDefenseTypeEvade:   return DefenseType::Evade;
        case verified_layout::kDefenseTypeCounter: return DefenseType::Counter;
        case verified_layout::kDefenseTypeAttack:  return DefenseType::Attack;
        default:                                   return DefenseType::Attack;
    }
}

const char* MapSinTypeCode(int32_t sinCode) noexcept {
    switch (sinCode) {
        case 0: return "WRATH";
        case 1: return "LUST";
        case 2: return "SLOTH";
        case 3: return "GLUTTONY";
        case 4: return "GLOOM";
        case 5: return "PRIDE";
        case 6: return "ENVY";
        default: return "";
    }
}

void* GetSkillFromUnitSin(void* unitSin, const GameBindings& bindings) {
    if (unitSin == nullptr || !IsReadablePtr(unitSin, 0x38)) {
        return nullptr;
    }
    if (bindings.unitSinGetSkill.IsValid() && bindings.unitSinGetSkill.paramCount == 0) {
        void* skillModel = nullptr;
        if (SafeCall2<void*>(bindings.unitSinGetSkill.methodPointer,
                             unitSin,
                             bindings.unitSinGetSkill.methodInfo,
                             skillModel) &&
            skillModel != nullptr) {
            return skillModel;
        }
    }
    // Fallback: inspect _currentAction (+0x30) -> _skill (+0x20)
    void* action = nullptr;
    if (SafeReadPtrAt(unitSin, verified_layout::kUnitSinCurrentActionOff, action) && action != nullptr) {
        void* skillModel = nullptr;
        if (SafeReadPtrAt(action, verified_layout::kBattleActionSkillOffset, skillModel) &&
            skillModel != nullptr) {
            return skillModel;
        }
    }
    return nullptr;
}

int32_t GetUnitSinOption(void* unitSin, const GameBindings& bindings) {
    if (unitSin == nullptr || !IsReadablePtr(unitSin, verified_layout::kUnitSinOptionOffset + 4)) {
        return -1;
    }
    if (bindings.unitSinGetSinOption.IsValid() && bindings.unitSinGetSinOption.paramCount == 0) {
        int32_t opt = -1;
        if (SafeCall2<int32_t>(bindings.unitSinGetSinOption.methodPointer,
                               unitSin,
                               bindings.unitSinGetSinOption.methodInfo,
                               opt)) {
            return opt;
        }
    }
    int32_t rawOpt = -1;
    SafeReadAt<int32_t>(unitSin, verified_layout::kUnitSinOptionOffset, rawOpt);
    return rawOpt;
}

bool TryReadSkillCanDuel(void* skillModel,
                         DefenseType defType,
                         const GameBindings& bindings) {
    // Verified layout (#76): NEVER call 2-arg SkillModel.CanDuel(null, null) (can NPE in abilities).
    // 1. Check SkillModel.overrideCanDuel (Nullable<bool>: +0x69 hasValue, +0x6A value).
    if (skillModel != nullptr && IsReadablePtr(skillModel, bindings.offSkillOverrideCanDuel + 2)) {
        uint8_t hasOverride = 0;
        uint8_t overrideVal = 0;
        if (SafeReadAt<uint8_t>(skillModel, bindings.offSkillOverrideCanDuel, hasOverride) &&
            hasOverride != 0 &&
            SafeReadAt<uint8_t>(skillModel, bindings.offSkillOverrideCanDuel + 1, overrideVal)) {
            return overrideVal != 0;
        }
    }

    // 2. Read SkillModel._skillData (+0x10) -> SkillDataModel.canDuel (+0x134, 12B ObscuredBool)
    //    purely via SEH memory read (zero IL2CPP calls, zero ACTk detector triggers).
    if (skillModel != nullptr) {
        void* skillData = nullptr;
        if (SafeReadPtrAt(skillModel, bindings.offSkillData, skillData) &&
            skillData != nullptr &&
            IsReadablePtr(skillData, bindings.offSkillDataCanDuel + 12)) {
            const auto* src = reinterpret_cast<const uint8_t*>(skillData) + bindings.offSkillDataCanDuel;
            bool decrypted = false;
            if (SafeReadObfuscatedBool12(src, decrypted)) {
                return decrypted;
            }
        }
    }

    // 3. Conservative fallback: Attack/Evade clash; Guard/Counter default false unless resolved above.
    return (defType == DefenseType::Attack || defType == DefenseType::Evade);
}

void* FindDefaultDefenseSkillModel(void* sinActionModel,
                                   void* ownerUnitModel,
                                   const GameBindings& bindings) {
    if (ownerUnitModel == nullptr ||
        !bindings.unitGetSkillList.IsValid() ||
        bindings.unitGetSkillList.paramCount != 0) {
        return nullptr;
    }

    int32_t slotIndex = 0;
    if (sinActionModel != nullptr) {
        void* actionSlot = nullptr;
        if (SafeReadPtrAt(sinActionModel, bindings.offSinActionSlot, actionSlot) &&
            actionSlot != nullptr &&
            IsReadablePtr(actionSlot, bindings.offActionSlotIndex + sizeof(int32_t))) {
            int32_t idxVal = 0;
            if (SafeReadAt<int32_t>(actionSlot, bindings.offActionSlotIndex, idxVal) && idxVal >= 0) {
                slotIndex = idxVal;
            }
        }
    }

    int32_t defaultDefSkillId = 0;
    if (bindings.unitGetDefaultDefenseSkillId.IsValid() &&
        bindings.unitGetDefaultDefenseSkillId.paramCount == 1) {
        int32_t defId = 0;
        if (SafeCall3<int32_t>(bindings.unitGetDefaultDefenseSkillId.methodPointer,
                               ownerUnitModel,
                               slotIndex,
                               bindings.unitGetDefaultDefenseSkillId.methodInfo,
                               defId) &&
            defId > 0) {
            defaultDefSkillId = defId;
        }
    }

    void* skillListObj = nullptr;
    if (!SafeCall2<void*>(bindings.unitGetSkillList.methodPointer,
                          ownerUnitModel,
                          bindings.unitGetSkillList.methodInfo,
                          skillListObj) ||
        skillListObj == nullptr) {
        return nullptr;
    }

    std::vector<void*> rawSkills;
    if (!SafeReadIl2CppListRefs(skillListObj, rawSkills, 32) || rawSkills.empty()) {
        return nullptr;
    }

    void* firstDefenseCandidate = nullptr;
    for (void* skillObj : rawSkills) {
        if (skillObj == nullptr || !IsReadablePtr(skillObj, 0x20)) {
            continue;
        }
        int32_t id = 0;
        if (bindings.skillGetID.IsValid() && bindings.skillGetID.paramCount == 0) {
            SafeCall2<int32_t>(bindings.skillGetID.methodPointer, skillObj, bindings.skillGetID.methodInfo, id);
        }
        if (defaultDefSkillId > 0 && id == defaultDefSkillId) {
            return skillObj;
        }
        if (firstDefenseCandidate == nullptr &&
            bindings.skillGetDefenseType.IsValid() &&
            bindings.skillGetDefenseType.paramCount == 0) {
            int32_t defCode = 0;
            if (SafeCall2<int32_t>(bindings.skillGetDefenseType.methodPointer,
                                   skillObj,
                                   bindings.skillGetDefenseType.methodInfo,
                                   defCode) &&
                (defCode == verified_layout::kDefenseTypeGuard ||
                 defCode == verified_layout::kDefenseTypeEvade ||
                 defCode == verified_layout::kDefenseTypeCounter)) {
                firstDefenseCandidate = skillObj;
            }
        }
    }

    return firstDefenseCandidate;
}

}  // namespace

bool ReadSkillView(void* skillModel,
                   int slotIndex,
                   void* ownerUnitModel,
                   const GameBindings& bindings,
                   SkillView& outSkill) {
    outSkill = SkillView{};
    outSkill.slotIndex = slotIndex;
    if (skillModel == nullptr || !IsReadablePtr(skillModel, 0x20)) {
        return false;
    }

    if (diag::Enabled()) {
        static bool dumpedFirstSkill = false;
        if (!dumpedFirstSkill) {
            dumpedFirstSkill = true;
            diag::DumpInstanceFields(skillModel, "SkillModel#1");
        }
    }

    // 1. SkillModel.GetID()
    if (bindings.skillGetID.IsValid() && bindings.skillGetID.paramCount == 0) {
        int32_t id = 0;
        if (SafeCall2<int32_t>(bindings.skillGetID.methodPointer,
                               skillModel,
                               bindings.skillGetID.methodInfo,
                               id)) {
            outSkill.id = id;
        }
    } else {
        int32_t rawId = 0;
        if (SafeReadAt<int32_t>(skillModel, 0x10, rawId)) {
            outSkill.id = rawId;
        }
    }

    // 2. SkillModel.GetDefenseType() -> TD[20095]: NONE=0, GUARD=1, EVADE=2, COUNTER=3, ATTACK=4, NON_ACTION=5
    bool hasDefType = false;
    if (bindings.skillGetDefenseType.IsValid() && bindings.skillGetDefenseType.paramCount == 0) {
        int32_t defCode = 0;
        if (SafeCall2<int32_t>(bindings.skillGetDefenseType.methodPointer,
                               skillModel,
                               bindings.skillGetDefenseType.methodInfo,
                               defCode)) {
            if (defCode == verified_layout::kDefenseTypeNone ||
                defCode == verified_layout::kDefenseTypeNonAction) {
                outSkill.defType = DefenseType::Attack;
                outSkill.usable = false;
            } else {
                outSkill.defType = MapDefenseTypeCode(defCode);
            }
            hasDefType = true;
        }
    }
    if (!hasDefType && bindings.skillIsDefense.IsValid() && bindings.skillIsDefense.paramCount == 0) {
        bool isDef = false;
        if (SafeCall2<bool>(bindings.skillIsDefense.methodPointer,
                            skillModel,
                            bindings.skillIsDefense.methodInfo,
                            isDef)) {
            outSkill.defType = isDef ? DefenseType::Guard : DefenseType::Attack;
        }
    }

    outSkill.isDefenseSlot = (outSkill.defType != DefenseType::Attack);

    // 3. SkillModel.GetSkillDefaultPower() (verified replacement for non-existent GetDefaultValue)
    if (bindings.skillGetDefaultPower.IsValid() && bindings.skillGetDefaultPower.paramCount == 0) {
        int32_t baseVal = 0;
        if (SafeCall2<int32_t>(bindings.skillGetDefaultPower.methodPointer,
                               skillModel,
                               bindings.skillGetDefaultPower.methodInfo,
                               baseVal)) {
            outSkill.basePower = baseVal;
        }
    }

    // 4. SkillModel.GetSkillLevelCorrection()
    if (bindings.skillGetLevelCorrection.IsValid() && bindings.skillGetLevelCorrection.paramCount == 0) {
        int32_t corr = 0;
        if (SafeCall2<int32_t>(bindings.skillGetLevelCorrection.methodPointer,
                               skillModel,
                               bindings.skillGetLevelCorrection.methodInfo,
                               corr)) {
            outSkill.skillLevelCorrection = corr;
        }
    }

    // 5. SkillModel.GetSkillTier()
    if (bindings.skillGetTier.IsValid() && bindings.skillGetTier.paramCount == 0) {
        int32_t tier = 1;
        if (SafeCall2<int32_t>(bindings.skillGetTier.methodPointer,
                               skillModel,
                               bindings.skillGetTier.methodInfo,
                               tier) &&
            tier >= 1 && tier <= 3) {
            outSkill.tier = tier;
        }
    } else if (outSkill.id > 0 && !outSkill.isDefenseSlot) {
        const int mod10 = outSkill.id % 10;
        if (mod10 >= 1 && mod10 <= 3) {
            outSkill.tier = mod10;
        }
    }

    // 6. SkillModel.GetAttributeType() (verified replacement for GetSinType)
    if (bindings.skillGetAttributeType.IsValid() && bindings.skillGetAttributeType.paramCount == 0) {
        int32_t sinCode = -1;
        if (SafeCall2<int32_t>(bindings.skillGetAttributeType.methodPointer,
                               skillModel,
                               bindings.skillGetAttributeType.methodInfo,
                               sinCode)) {
            outSkill.sinAffinity = MapSinTypeCode(sinCode);
        }
    }

    // 7. Duel eligibility: read SkillModel.overrideCanDuel (+0x69/+0x6A) and SkillDataModel.canDuel (+0x134)
    //    so clashable Guard/Counter report canDuel=true (NEVER call 2-arg CanDuel(null, null)).
    outSkill.canDuel = TryReadSkillCanDuel(skillModel, outSkill.defType, bindings);

    // 8. Usability: SkillModel.IsSkillValid() && CanUseSkill(ownerUnitModel)
    if (bindings.skillIsSkillValid.IsValid() && bindings.skillIsSkillValid.paramCount == 0) {
        bool valid = true;
        if (SafeCall2<bool>(bindings.skillIsSkillValid.methodPointer,
                            skillModel,
                            bindings.skillIsSkillValid.methodInfo,
                            valid) &&
            !valid) {
            outSkill.usable = false;
        }
    }
    if (outSkill.usable && ownerUnitModel != nullptr &&
        bindings.skillCanUseSkill.IsValid() && bindings.skillCanUseSkill.paramCount == 1) {
        bool canUse = true;
        if (SafeCall3<bool>(bindings.skillCanUseSkill.methodPointer,
                            skillModel,
                            ownerUnitModel,
                            bindings.skillCanUseSkill.methodInfo,
                            canUse)) {
            outSkill.usable = canUse;
        }
    }

    // 9. Coins: SkillModel.get_CoinList() -> CoinModel (+0x38 _scale, +0x40 _operatorType)
    if (bindings.skillGetCoinList.IsValid() && bindings.skillGetCoinList.paramCount == 0) {
        void* coinListObj = nullptr;
        if (SafeCall2<void*>(bindings.skillGetCoinList.methodPointer,
                             skillModel,
                             bindings.skillGetCoinList.methodInfo,
                             coinListObj) &&
            coinListObj != nullptr) {
            std::vector<void*> rawCoins;
            if (SafeReadIl2CppListRefs(coinListObj, rawCoins, 16)) {
                outSkill.coins.reserve(rawCoins.size());
                for (void* coinObj : rawCoins) {
                    if (coinObj == nullptr || !IsReadablePtr(coinObj, verified_layout::kCoinOperatorTypeOffset + 4)) {
                        continue;
                    }
                    uint8_t destroyed = 0;
                    if (SafeReadAt<uint8_t>(coinObj, verified_layout::kCoinIsDestroyedOffset, destroyed) &&
                        destroyed != 0) {
                        continue;
                    }

                    int32_t scaleRaw = 0;
                    bool gotScale = false;
                    if (bindings.coinGetScale.IsValid() && bindings.coinGetScale.paramCount == 0) {
                        gotScale = SafeCall2<int32_t>(bindings.coinGetScale.methodPointer,
                                                      coinObj,
                                                      bindings.coinGetScale.methodInfo,
                                                      scaleRaw);
                    }
                    if (!gotScale) {
                        gotScale = SafeReadAt<int32_t>(coinObj, verified_layout::kCoinScaleOffset, scaleRaw);
                    }

                    int32_t opRaw = verified_layout::kOperatorAdd;
                    bool gotOp = false;
                    if (bindings.coinGetOperatorType.IsValid() && bindings.coinGetOperatorType.paramCount == 0) {
                        gotOp = SafeCall2<int32_t>(bindings.coinGetOperatorType.methodPointer,
                                                   coinObj,
                                                   bindings.coinGetOperatorType.methodInfo,
                                                   opRaw);
                    }
                    if (!gotOp) {
                        SafeReadAt<int32_t>(coinObj, verified_layout::kCoinOperatorTypeOffset, opRaw);
                    }

                    CoinView cv{};
                    if (opRaw == verified_layout::kOperatorSub) {
                        cv.op = CoinOp::Sub;
                    } else if (opRaw == verified_layout::kOperatorMul) {
                        cv.op = CoinOp::Mul;
                    } else {
                        cv.op = CoinOp::Add;
                    }
                    cv.power = scaleRaw;
                    outSkill.coins.push_back(cv);
                }
            }
        }
    }

    ApplySkillKeywordTags(outSkill, skillModel);
    diag::ProbeSkillKeywords(skillModel, outSkill.id);

    return outSkill.id != 0 || outSkill.basePower != 0 || !outSkill.coins.empty() || outSkill.isDefenseSlot;
}

bool ReadSinActionSkills(void* sinActionModel,
                         void* ownerUnitModel,
                         const GameBindings& bindings,
                         std::vector<SkillView>& outSkills,
                         int& outDefenseSkillIndex,
                         std::vector<void*>& outRawSkills,
                         std::vector<void*>& outRawUnitSins,
                         void*& outDefenseSkillModel,
                         void*& outKeptDefenseUnitSin) {
    outSkills.clear();
    outRawSkills.clear();
    outRawUnitSins.clear();
    outDefenseSkillIndex = -1;
    outDefenseSkillModel = nullptr;
    outKeptDefenseUnitSin = nullptr;

    if (sinActionModel == nullptr ||
        !IsReadablePtr(sinActionModel, bindings.offSinReplacedByDefense + sizeof(void*))) {
        return false;
    }

    void* currentSinListObj = nullptr;
    if (!SafeReadPtrAt(sinActionModel, bindings.offSinCurrentSinList, currentSinListObj) ||
        currentSinListObj == nullptr) {
        return false;
    }

    std::vector<void*> currentSins;
    if (!SafeReadIl2CppListRefs(currentSinListObj, currentSins, 16) || currentSins.empty()) {
        return false;
    }

    void* keptDefense = nullptr;
    SafeReadPtrAt(sinActionModel, bindings.offSinKeptDefenseSin, keptDefense);

    void* replacedAttack0 = nullptr;
    if (bindings.sinGetReplacedSinByDefenseSkill.IsValid() &&
        bindings.sinGetReplacedSinByDefenseSkill.paramCount == 0) {
        SafeCall2<void*>(bindings.sinGetReplacedSinByDefenseSkill.methodPointer,
                         sinActionModel,
                         bindings.sinGetReplacedSinByDefenseSkill.methodInfo,
                         replacedAttack0);
    }
    if (replacedAttack0 == nullptr) {
        SafeReadPtrAt(sinActionModel, bindings.offSinReplacedByDefense, replacedAttack0);
    }

    void* equippedDefenseUnitSin = nullptr;

    for (size_t i = 0; i < currentSins.size(); ++i) {
        void* unitSin = currentSins[i];
        if (unitSin == nullptr) {
            continue;
        }
        const int32_t opt = GetUnitSinOption(unitSin, bindings);
        if (opt == verified_layout::kUnitSinOptionEgo) {
            continue;  // Filter out EGO slots per #41
        }

        if (i == 0 && opt == verified_layout::kUnitSinOptionDefense) {
            // Slot 0 currently has defense equipped; restore original attack slot 0 from _replacedSinByDefenseSkill
            equippedDefenseUnitSin = unitSin;
            if (replacedAttack0 != nullptr) {
                unitSin = replacedAttack0;
            } else {
                continue;
            }
        } else if (opt == verified_layout::kUnitSinOptionDefense) {
            if (equippedDefenseUnitSin == nullptr) {
                equippedDefenseUnitSin = unitSin;
            }
            continue;
        }

        void* skillModel = GetSkillFromUnitSin(unitSin, bindings);
        if (skillModel == nullptr) {
            continue;
        }

        const int idx = static_cast<int>(outSkills.size());
        SkillView sv;
        if (!ReadSkillView(skillModel, idx, ownerUnitModel, bindings, sv)) {
            continue;
        }
        sv.slotIndex = idx;
        ApplyUnitSinMarkTags(sv, unitSin);
        outSkills.push_back(std::move(sv));
        outRawSkills.push_back(skillModel);
        outRawUnitSins.push_back(unitSin);
    }

    // Defense skill: either currently equipped at slot 0, cached in _keptDefenseSin (+0x20),
    // or resolved read-only from BattleUnitModel.GetDefaultDefenseSkillID(slotIndex) + GetSkillList()
    // when _keptDefenseSin has not yet been lazily instantiated by EquipDefenseSin().
    void* defUnitSin = (equippedDefenseUnitSin != nullptr) ? equippedDefenseUnitSin : keptDefense;
    void* defSkill = (defUnitSin != nullptr) ? GetSkillFromUnitSin(defUnitSin, bindings) : nullptr;
    if (defSkill == nullptr) {
        defSkill = FindDefaultDefenseSkillModel(sinActionModel, ownerUnitModel, bindings);
    }
    if (defSkill != nullptr) {
        const int idx = static_cast<int>(outSkills.size());
        SkillView defSv;
        if (ReadSkillView(defSkill, idx, ownerUnitModel, bindings, defSv)) {
            defSv.slotIndex = idx;
            defSv.isDefenseSlot = true;
            outDefenseSkillIndex = idx;
            outDefenseSkillModel = defSkill;
            outKeptDefenseUnitSin = defUnitSin;
            outSkills.push_back(std::move(defSv));
            outRawSkills.push_back(defSkill);
            outRawUnitSins.push_back(defUnitSin);  // nullptr when lazy; ApplyDefenseSelection calls EquipDefenseSin()
        }
    }

    return !outSkills.empty();
}

bool ReadUnitSkills(void* unitModel,
                    const GameBindings& bindings,
                    std::vector<SkillView>& outSkills,
                    int& outDefenseSkillIndex,
                    std::vector<void*>& outRawSkills,
                    void*& outDefenseSkillModel) {
    outSkills.clear();
    outRawSkills.clear();
    outDefenseSkillIndex = -1;
    outDefenseSkillModel = nullptr;

    if (unitModel == nullptr || !bindings.unitGetSkillList.IsValid() ||
        bindings.unitGetSkillList.paramCount != 0) {
        return false;
    }

    void* skillListObj = nullptr;
    if (!SafeCall2<void*>(bindings.unitGetSkillList.methodPointer,
                          unitModel,
                          bindings.unitGetSkillList.methodInfo,
                          skillListObj) ||
        skillListObj == nullptr) {
        return false;
    }

    std::vector<void*> rawList;
    if (!SafeReadIl2CppListRefs(skillListObj, rawList, 32)) {
        return false;
    }

    outSkills.reserve(rawList.size());
    outRawSkills.reserve(rawList.size());
    for (size_t i = 0; i < rawList.size(); ++i) {
        SkillView sv;
        const int idx = static_cast<int>(outSkills.size());
        if (!ReadSkillView(rawList[i], idx, unitModel, bindings, sv)) {
            continue;
        }
        sv.slotIndex = idx;
        if (sv.isDefenseSlot && outDefenseSkillIndex < 0) {
            outDefenseSkillIndex = idx;
            outDefenseSkillModel = rawList[i];
        }
        outSkills.push_back(std::move(sv));
        outRawSkills.push_back(rawList[i]);
    }

    return !outSkills.empty();
}

}  // namespace smartp
