#include "smartp/apply.h"

#include "smartp/log.h"
#include "smartp/platform.h"
#include "smartp/safe_call.h"

#include <string>
#include <vector>

namespace smartp {

// Verified write-method signatures from 2026-11-26 static disassembly (#36/#41):
//   SinActionModel_Player.DeSelectSin()                           argc=0  (vtable 11, 0x018B13F0)
//   SinActionModel_Player.SelectSin(UnitSinModel)                 argc=1  (vtable 9,  0x018B1450)
//   SinActionModel.SelectSin(UnitSinModel, SinActionModel)        argc=2  (vtable 10, 0x018A64B0)
//   SinActionModel_Player.EquipDefenseSin()                       argc=0  (vtable 28, 0x018B07B0, void)
//   SinActionModel_Player.UnEquipDefenseSin(bool, bool)           argc=2  (vtable 29, 0x018B0D90, void)
//   SinActionModel_Player.IsAlreadyEquipedDefense()               argc=0  (vtable 26, 0x018AF8A0, bool)
//   SinManager.DeselectAllSin(bool)                               argc=1  (0x036928A0)
//   SinManager.CancelAutoSelect()                                 argc=0  (0x03692C90)
//   SinManager.SelectWithIdxs(List<int>, List<SinActionModel>)    argc=2  (0x036924A0)
//   SinManager/AutoTargetManager.Init()                           argc=0  (0x03697A10)
//
// IL2CPP x64 ABI: (this, args..., const MethodInfo*).

namespace {

bool IsLiveObject(const void* p, size_t minSize) noexcept {
    return p != nullptr && IsReadablePtr(p, minSize);
}

bool IsPlayerSinAction(const GameBindings& b, void* sinActionModel) noexcept {
    if (sinActionModel == nullptr || b.kSinActionModelPlayer == nullptr) {
        return false;
    }
    if (b.runtime == nullptr) {
        return true;
    }
    Il2CppClass* objCls = b.runtime->GetObjectClass(sinActionModel);
    for (int depth = 0; objCls != nullptr && depth < 4; ++depth) {
        if (objCls == b.kSinActionModelPlayer) {
            return true;
        }
        objCls = b.runtime->GetParentClass(objCls);
    }
    return false;
}

void* ReadCurrentSinSlot0(const GameBindings& b, void* sinActionModel) noexcept {
    void* currentSinListObj = nullptr;
    if (!SafeReadPtrAt(sinActionModel, b.offSinCurrentSinList, currentSinListObj) ||
        currentSinListObj == nullptr) {
        return nullptr;
    }
    std::vector<void*> items;
    if (!SafeReadIl2CppListRefs(currentSinListObj, items, 8) || items.empty()) {
        return nullptr;
    }
    return items[0];
}

struct EquippedDefenseRecord {
    void* sinActionModel = nullptr;
    void* unitModel = nullptr;
};

void SyncOperationSlotUI(const GameBindings& b,
                       const CaptureContext& ctx,
                       void* sinActionModel,
                       void* unitModel,
                       bool revealDefEffect) {
    if (!b.uiSyncAvailable) {
        return;
    }
    if (!IsLiveObject(sinActionModel, 0x88)) {
        LogWarn("apply", "SyncOperationSlotUI skipped: sinActionModel not readable.");
        return;
    }

    void* uiRoot = AcquireBattleUIRoot(b);
    if (uiRoot == nullptr) {
        LogWarn("apply", "SyncOperationSlotUI skipped: BattleUIRoot._instance unavailable.");
        return;
    }

    void* newOpCtrl = nullptr;
    if (b.battleUIRootGetNewOpCtrl.IsValid() && b.battleUIRootGetNewOpCtrl.paramCount == 0) {
        SafeCall2<void*>(b.battleUIRootGetNewOpCtrl.methodPointer,
                         uiRoot,
                         b.battleUIRootGetNewOpCtrl.methodInfo,
                         newOpCtrl);
    }
    if (newOpCtrl == nullptr) {
        void* basicCtrl = nullptr;
        if (SafeReadPtrAt(uiRoot, b.offBattleUIRootBasicCtrl, basicCtrl) &&
            IsLiveObject(basicCtrl, b.offBasicUICtrlNewOpCtrl + sizeof(void*))) {
            SafeReadPtrAt(basicCtrl, b.offBasicUICtrlNewOpCtrl, newOpCtrl);
        }
    }
    if (!IsLiveObject(newOpCtrl, 0x20)) {
        LogWarn("apply", "SyncOperationSlotUI skipped: NewOperationController unavailable.");
        return;
    }

    void* uiSlot = nullptr;
    if (!SafeCall3<void*>(b.newOpCtrlGetSinActionSlot.methodPointer,
                          newOpCtrl,
                          sinActionModel,
                          b.newOpCtrlGetSinActionSlot.methodInfo,
                          uiSlot) ||
        !IsLiveObject(uiSlot, b.offNewOpSlotPortrait + sizeof(void*))) {
        LogWarn("apply", "SyncOperationSlotUI skipped: NewOperationController.GetSinActionSlot returned null.");
        return;
    }

    // Prefer existing BattleUnitView stored on _portraitSlot (+0x48) -> _view (+0x1B0);
    // fall back to BattleObjectManager.GetView(unitModel) if null.
    void* unitView = nullptr;
    void* portraitSlot = nullptr;
    if (SafeReadPtrAt(uiSlot, b.offNewOpSlotPortrait, portraitSlot) &&
        IsLiveObject(portraitSlot, b.offNewOpPortraitView + sizeof(void*))) {
        SafeReadPtrAt(portraitSlot, b.offNewOpPortraitView, unitView);
    }
    if (unitView == nullptr && ctx.battleObjectManager != nullptr && unitModel != nullptr &&
        b.bomGetView.IsValid() && b.bomGetView.paramCount == 1) {
        SafeCall3<void*>(b.bomGetView.methodPointer,
                         ctx.battleObjectManager,
                         unitModel,
                         b.bomGetView.methodInfo,
                         unitView);
    }
    if (unitView == nullptr) {
        LogWarn("apply", "SyncOperationSlotUI skipped: BattleUnitView unavailable.");
        return;
    }

    if (!SafeCallVoid5(b.newOpSinActionSlotSetData.methodPointer,
                       uiSlot,
                       sinActionModel,
                       unitView,
                       static_cast<uintptr_t>(0),  // isRoundStart = false
                       b.newOpSinActionSlotSetData.methodInfo)) {
        LogWarn("apply", "SyncOperationSlotUI failed: NewOperationSinActionSlot.SetData faulted.");
        return;
    }

    if (revealDefEffect &&
        b.newOpSinSlotRevealDefEffect.IsValid() &&
        b.newOpSinSlotRevealDefEffect.paramCount == 0) {
        void* firstSinSlot = nullptr;
        if (SafeReadPtrAt(uiSlot, b.offNewOpSlotFirstSin, firstSinSlot) &&
            IsLiveObject(firstSinSlot, 0x20)) {
            if (!SafeCallVoid2(b.newOpSinSlotRevealDefEffect.methodPointer,
                               firstSinSlot,
                               b.newOpSinSlotRevealDefEffect.methodInfo)) {
                LogWarn("apply", "SyncOperationSlotUI warning: RevelEquipedDefEffect faulted.");
            }
        } else {
            LogWarn("apply", "SyncOperationSlotUI warning: _firstSinSlot unreadable for RevelEquipedDefEffect.");
        }
    }
}

void PerformRollbackCleanup(void* autoTargetMgr,
                            const GameBindings& b,
                            const CaptureContext& ctx,
                            const std::vector<EquippedDefenseRecord>& equippedDefenseSlots) {
    // 1. Unequip any defense skills that SmartP equipped during this turn and restore slot UI.
    if (b.sinUnEquipDefenseSin.IsValid()) {
        for (const EquippedDefenseRecord& rec : equippedDefenseSlots) {
            if (IsLiveObject(rec.sinActionModel, 0x88)) {
                SafeCallVoid4(b.sinUnEquipDefenseSin.methodPointer,
                              rec.sinActionModel,
                              static_cast<uintptr_t>(1),  // isCommandPhase = true
                              static_cast<uintptr_t>(1),  // forceToUnequip = true
                              b.sinUnEquipDefenseSin.methodInfo);
                SyncOperationSlotUI(b, ctx, rec.sinActionModel, rec.unitModel, false);
            }
        }
    }

    // 2. Reset SinManager selection state and AutoTargetManager before hook_entry re-runs originalFn.
    if (ctx.sinManager != nullptr && IsLiveObject(ctx.sinManager, 0x94)) {
        if (b.sinMgrCancelAutoSelect.IsValid()) {
            SafeCallVoid2(b.sinMgrCancelAutoSelect.methodPointer,
                          ctx.sinManager,
                          b.sinMgrCancelAutoSelect.methodInfo);
        } else if (b.sinMgrDeselectAllSin.IsValid()) {
            SafeCallVoid3(b.sinMgrDeselectAllSin.methodPointer,
                          ctx.sinManager,
                          static_cast<uintptr_t>(0),  // false
                          b.sinMgrDeselectAllSin.methodInfo);
        }
    }
    if (b.autoTargetInit.IsValid() && IsLiveObject(autoTargetMgr, 0x30)) {
        SafeCallVoid2(b.autoTargetInit.methodPointer,
                      autoTargetMgr,
                      b.autoTargetInit.methodInfo);
    }
}

bool ApplyDefenseSelection(const GameBindings& b,
                           const CaptureContext& ctx,
                           const RuntimeSlotHandle& my,
                           const PlannedSlotAction& action,
                           const RuntimeSlotHandle* enemy,
                           std::vector<EquippedDefenseRecord>& equippedDefenseSlots,
                           std::string& why) {
    // All preconditions checked BEFORE any write. Note keptDefenseUnitSin may be nullptr before
    // the first EquipDefenseSin() call on this slot; EquipDefenseSin() lazily constructs it.
    if (!IsLiveObject(my.sinActionModel, 0x88) || !IsPlayerSinAction(b, my.sinActionModel)) {
        why = "slot is not a readable SinActionModel_Player";
        return false;
    }
    const bool isFocused = (ctx.snapshot.encounterType == EncounterType::AbnormalityFocused);
    const bool wantTarget = isFocused && (action.targetEnemySlotId >= 0);
    if (wantTarget && (enemy == nullptr || !IsLiveObject(enemy->sinActionModel, 0x88))) {
        why = "target enemy SinActionModel missing for defense clash";
        return false;
    }

    // 1. Always DeSelectSin() first so any prior attack selection (including currentSinList[1])
    //    is cleanly cleared and EquipDefenseSin() runs deterministically.
    if (!SafeCallVoid2(b.sinDeSelectSin.methodPointer,
                       my.sinActionModel,
                       b.sinDeSelectSin.methodInfo)) {
        why = "DeSelectSin before defense faulted";
        return false;
    }

    bool alreadyEquipped = false;
    if (!SafeCall2<bool>(b.sinIsAlreadyEquipedDefense.methodPointer,
                         my.sinActionModel,
                         b.sinIsAlreadyEquipedDefense.methodInfo,
                         alreadyEquipped)) {
        why = "IsAlreadyEquipedDefense faulted";
        return false;
    }

    // 2. Swap currentSinList[0] with _keptDefenseSin (lazily constructing it if nullptr).
    if (!alreadyEquipped) {
        if (!SafeCallVoid2(b.sinEquipDefenseSin.methodPointer,
                           my.sinActionModel,
                           b.sinEquipDefenseSin.methodInfo)) {
            why = "EquipDefenseSin faulted";
            return false;
        }
        bool nowEquipped = false;
        if (!SafeCall2<bool>(b.sinIsAlreadyEquipedDefense.methodPointer,
                             my.sinActionModel,
                             b.sinIsAlreadyEquipedDefense.methodInfo,
                             nowEquipped) ||
            !nowEquipped) {
            why = "EquipDefenseSin did not equip defense (gate/state rejected)";
            return false;
        }
        equippedDefenseSlots.push_back(EquippedDefenseRecord{my.sinActionModel, my.unitModel});
    }

    // 3. Explicitly select the swapped defense UnitSinModel at currentSinList[0] in BOTH
    //    Focused (2-arg with target) and Normal/untargeted (1-arg) battles.
    void* defUnitSin = ReadCurrentSinSlot0(b, my.sinActionModel);
    if (defUnitSin == nullptr) {
        defUnitSin = my.keptDefenseUnitSin;
    }
    if (!IsLiveObject(defUnitSin, 0x38)) {
        why = "equipped defense UnitSinModel not readable";
        return false;
    }

    if (wantTarget) {
        if (!SafeCallVoid4(b.sinSelectSin2.methodPointer,
                           my.sinActionModel,
                           defUnitSin,
                           enemy->sinActionModel,
                           b.sinSelectSin2.methodInfo)) {
            why = "SelectSin(UnitSinModel, SinActionModel) for defense faulted";
            return false;
        }
    } else {
        if (!SafeCallVoid3(b.sinSelectSin1.methodPointer,
                           my.sinActionModel,
                           defUnitSin,
                           b.sinSelectSin1.methodInfo)) {
            why = "SelectSin(UnitSinModel) for defense faulted";
            return false;
        }
    }

    // 4. Sync NewOperationSinActionSlot._firstSinSlot UI so slot 1 shows the defense icon
    //    and link lines anchor cleanly through slot 1 instead of falling back to the portrait.
    SyncOperationSlotUI(b, ctx, my.sinActionModel, my.unitModel, !alreadyEquipped);

    return true;
}

bool ApplyAttackSelection(const GameBindings& b,
                          const CaptureContext& ctx,
                          const RuntimeSlotHandle& my,
                          const PlannedSlotAction& action,
                          const RuntimeSlotHandle* enemy,
                          std::string& why) {
    // All preconditions checked BEFORE any write.
    if (!IsLiveObject(my.sinActionModel, 0x88) || !IsPlayerSinAction(b, my.sinActionModel)) {
        why = "slot is not a readable SinActionModel_Player";
        return false;
    }
    if (action.chosenSkillIndex < 0 ||
        static_cast<size_t>(action.chosenSkillIndex) >= my.availableUnitSins.size()) {
        why = "UnitSinModel index out of range";
        return false;
    }
    void* unitSin = my.availableUnitSins[static_cast<size_t>(action.chosenSkillIndex)];
    if (!IsLiveObject(unitSin, 0x38)) {
        why = "UnitSinModel not readable";
        return false;
    }

    // 普通战也允许显式指定目标：指令标对象经常不在打本槽位，不指定就打不到它。
    const bool wantTarget = action.targetEnemySlotId >= 0;
    if (wantTarget && (enemy == nullptr || !IsLiveObject(enemy->sinActionModel, 0x88))) {
        why = "target enemy SinActionModel missing";
        return false;
    }

    // If native or prior input equipped defense on this slot, unequip cleanly before selecting attack.
    bool alreadyEquipped = false;
    if (!SafeCall2<bool>(b.sinIsAlreadyEquipedDefense.methodPointer,
                         my.sinActionModel,
                         b.sinIsAlreadyEquipedDefense.methodInfo,
                         alreadyEquipped)) {
        why = "IsAlreadyEquipedDefense faulted";
        return false;
    }
    if (alreadyEquipped) {
        if (!SafeCallVoid4(b.sinUnEquipDefenseSin.methodPointer,
                           my.sinActionModel,
                           static_cast<uintptr_t>(1),  // isCommandPhase = true
                           static_cast<uintptr_t>(0),  // forceToUnequip = false
                           b.sinUnEquipDefenseSin.methodInfo)) {
            why = "UnEquipDefenseSin faulted";
            return false;
        }
    }

    if (!SafeCallVoid2(b.sinDeSelectSin.methodPointer,
                       my.sinActionModel,
                       b.sinDeSelectSin.methodInfo)) {
        why = "DeSelectSin faulted";
        return false;
    }

    if (wantTarget) {
        if (!SafeCallVoid4(b.sinSelectSin2.methodPointer,
                           my.sinActionModel,
                           unitSin,
                           enemy->sinActionModel,
                           b.sinSelectSin2.methodInfo)) {
            why = "SelectSin(UnitSinModel, SinActionModel) faulted";
            return false;
        }
    } else {
        if (!SafeCallVoid3(b.sinSelectSin1.methodPointer,
                           my.sinActionModel,
                           unitSin,
                           b.sinSelectSin1.methodInfo)) {
            why = "SelectSin(UnitSinModel) faulted";
            return false;
        }
    }

    if (alreadyEquipped) {
        SyncOperationSlotUI(b, ctx, my.sinActionModel, my.unitModel, false);
    }

    return true;
}

// 读完写入结果：游戏自己认下的目标槽位，用来确认“指令对象”确实被改过去了。
void VerifyAppliedTargets(const GameBindings& b, const CaptureContext& ctx, const TurnPlan& plan) {
    if (!b.battleActionGetMainTargetSinAction.IsValid() ||
        b.battleActionGetMainTargetSinAction.paramCount != 0) {
        return;
    }
    for (const PlannedSlotAction& action : plan.actions) {
        if (action.kind == ActionKind::Native || action.targetEnemySlotId < 0) {
            continue;
        }
        const RuntimeSlotHandle* my = ctx.FindMySlotHandle(action.mySlotId);
        if (my == nullptr || my->sinActionModel == nullptr) {
            continue;
        }
        // SelectSin 换招后会更新 SinActionModel._currentBattleAction，必须先读实时指针而非覆写前缓存。
        void* battleAction = nullptr;
        if (b.sinGetCurrentBattleAction.IsValid() &&
            b.sinGetCurrentBattleAction.paramCount == 0) {
            SafeCall2<void*>(b.sinGetCurrentBattleAction.methodPointer,
                             my->sinActionModel,
                             b.sinGetCurrentBattleAction.methodInfo,
                             battleAction);
        }
        if (battleAction == nullptr) {
            SafeReadPtrAt(my->sinActionModel, b.offSinCurrentBattleAction, battleAction);
        }
        if (battleAction == nullptr) {
            battleAction = my->currentBattleAction;
        }
        if (battleAction == nullptr) {
            LogWarn("apply", "verify slot#" + std::to_string(action.mySlotId) + ": no battle action");
            continue;
        }
        void* targetSin = nullptr;
        if (!SafeCall2<void*>(b.battleActionGetMainTargetSinAction.methodPointer,
                              battleAction,
                              b.battleActionGetMainTargetSinAction.methodInfo,
                              targetSin) ||
            targetSin == nullptr) {
            LogWarn("apply", "verify slot#" + std::to_string(action.mySlotId) + ": target unreadable");
            continue;
        }
        int actual = -1;
        for (const auto& enemyHandle : ctx.enemySlotHandles) {
            if (enemyHandle.sinActionModel == targetSin) {
                actual = enemyHandle.slotId;
                break;
            }
        }
        LogInfo("apply", "verify slot#" + std::to_string(action.mySlotId) +
                             " planned=" + std::to_string(action.targetEnemySlotId) +
                             " actual=" + std::to_string(actual));
    }
}

}  // namespace

// Hard Boundary #3: Sole write path to game selection state.
// Never mutates damage, HP, SP, buffs, currency, or loot.
ApplyResult ApplyTurnPlan(void* autoTargetMgr,
                          const GameBindings& bindings,
                          const CaptureContext& ctx,
                          const TurnPlan& plan) {
    ApplyResult result{};
    result.totalPlannedSlots = plan.actions.size();

    if (!plan.HasAnyOverride() || !bindings.writePathAvailable) {
        result.skippedNative = plan.actions.size();
        return result;
    }

    std::vector<EquippedDefenseRecord> equippedDefenseSlots;
    equippedDefenseSlots.reserve(plan.actions.size());

    // Normal battles: refresh the native pairing BEFORE overlaying explicit targets. Running this
    // after the overrides re-paired every slot back to its default enemy and threw away the target
    // we had just selected (指令对象就是被这一步换回去的).
    if (ctx.snapshot.encounterType != EncounterType::AbnormalityFocused &&
        ctx.sinManager != nullptr &&
        IsLiveObject(ctx.sinManager, 0x94) &&
        bindings.sinMgrGetInstancesInOrder.IsValid() &&
        bindings.sinMgrUpdateAllPlayerTargets.IsValid()) {
        void* ordersList = nullptr;
        if (SafeCall2<void*>(bindings.sinMgrGetInstancesInOrder.methodPointer,
                             ctx.sinManager,
                             bindings.sinMgrGetInstancesInOrder.methodInfo,
                             ordersList) &&
            ordersList != nullptr) {
            if (!SafeCallVoid3(bindings.sinMgrUpdateAllPlayerTargets.methodPointer,
                               ctx.sinManager,
                               ordersList,
                               bindings.sinMgrUpdateAllPlayerTargets.methodInfo)) {
                LogWarn("apply", "SinManager.UpdateAllPlayerTargets faulted before normal-battle overrides.");
            }
        } else {
            LogWarn("apply", "SinManager.GetInstancesInOrder returned null/faulted.");
        }
    }

    for (const PlannedSlotAction& action : plan.actions) {
        if (action.kind == ActionKind::Native) {
            ++result.skippedNative;
            continue;
        }

        ++result.attemptedOverrides;
        const RuntimeSlotHandle* my = ctx.FindMySlotHandle(action.mySlotId);
        const RuntimeSlotHandle* enemy =
            (action.targetEnemySlotId >= 0) ? ctx.FindEnemySlotHandle(action.targetEnemySlotId) : nullptr;

        std::string why;
        bool ok = false;
        if (my == nullptr) {
            why = "slot handle missing";
        } else if (action.useDefenseSkill) {
            ok = ApplyDefenseSelection(bindings, ctx, *my, action, enemy, equippedDefenseSlots, why);
        } else {
            ok = ApplyAttackSelection(bindings, ctx, *my, action, enemy, why);
        }

        if (ok) {
            ++result.appliedOverrides;
            result.anyWritten = true;
            continue;
        }

        ++result.failedOverrides;
        result.rollbackRequired = true;
        LogWarn("apply",
                "Override failed for slot#" + std::to_string(action.mySlotId) + " (" +
                    ActionKindToString(action.kind) + "): " + why + "; rolling back whole turn to native.");
        PerformRollbackCleanup(autoTargetMgr, bindings, ctx, equippedDefenseSlots);
        break;
    }

    VerifyAppliedTargets(bindings, ctx, plan);

    return result;
}

}  // namespace smartp
