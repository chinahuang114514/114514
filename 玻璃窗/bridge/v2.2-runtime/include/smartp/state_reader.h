#pragma once

#include "smartp/il2cpp_runtime.h"
#include "smartp/snapshot.h"

#include <cstddef>
#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

namespace smartp {

// Verified 2026-11-26 layout constants (from static disassembly + v39 metadata).
// Methods are ALWAYS resolved at runtime via IL2CPP reflection; these offsets are used
// for fields that have no managed getter or as SEH-guarded fallbacks.
namespace verified_layout {

// BattleUnitModel fields
constexpr size_t kUnitDataModelOffset      = 0x10;
constexpr size_t kUnitOriginUnitIdOffset   = 0x74;
constexpr size_t kUnitAssistanceFlagOffset = 0x80;  // == 3 means Assistance
constexpr int32_t kAssistanceFlagValue     = 3;
constexpr size_t kUnitActionSlotDetailOff  = 0x98;
constexpr size_t kUnitBuffDetailOffset     = 0x100;
constexpr size_t kUnitOriginSpeedOffset    = 0xDC;  // fixed-point x1000
constexpr size_t kUnitCurrentSpeedOffset   = 0xE0;  // fixed-point x1000 (<0 => fallback to +0xDC)
constexpr size_t kUnitSpeedFixedOffset     = 0xE4;  // bool
constexpr size_t kUnitStatusModelOffset    = 0x168;

// BattleObjectManager fields
constexpr size_t kBomUnitListOffset        = 0x78;

// ActionSlotDetail fields
constexpr size_t kActionSlotDetailSinList  = 0x20;  // List<SinActionModel>

// SinActionModel / SinActionModel_Player fields
constexpr size_t kSinUnitModelOffset       = 0x10;
constexpr size_t kSinKeptDefenseSinOffset  = 0x20;  // UnitSinModel* _keptDefenseSin
constexpr size_t kSinReadySinListOffset    = 0x30;  // List<UnitSinModel>
constexpr size_t kSinCurrentSinListOffset  = 0x40;  // List<UnitSinModel>
constexpr size_t kSinCurrentSelectSinOff   = 0x48;  // UnitSinModel*
constexpr size_t kSinReplacedByDefOffset   = 0x60;  // UnitSinModel* _replacedSinByDefenseSkill
constexpr size_t kSinActionSlotOffset      = 0x68;  // ActionSlotModel*
constexpr size_t kSinCurrentBattleActOff   = 0x70;  // BattleActionModel*
constexpr size_t kSinModifiedSpeedOffset   = 0x7C;  // int32
constexpr size_t kSinInstanceIdOffset      = 0x84;  // int32

// UnitSinModel fields
constexpr size_t kUnitSinSkillIdOffset     = 0x10;  // int32
constexpr size_t kUnitSinOptionOffset      = 0x14;  // SIN_OPTION: 0=Normal, 1=Ego, 2=Defense
constexpr int32_t kUnitSinOptionNormal     = 0;
constexpr int32_t kUnitSinOptionEgo        = 1;
constexpr int32_t kUnitSinOptionDefense    = 2;
constexpr size_t kUnitSinUnitModelOffset   = 0x18;  // BattleUnitModel*
constexpr size_t kUnitSinUsedCostOffset    = 0x28;  // bool
constexpr size_t kUnitSinCurrentActionOff  = 0x30;  // BattleActionModel*

// BattleActionModel fields
constexpr size_t kBattleActionSinOffset    = 0x10;  // UnitSinModel*
constexpr size_t kBattleActionUnitOffset   = 0x18;  // BattleUnitModel*
constexpr size_t kBattleActionSkillOffset  = 0x20;  // SkillModel*
constexpr size_t kBattleActionSysAbilityOff = 0x68; // BattleActionSystemAbilityDetail*
constexpr size_t kBattleActionSinActionOff = 0x78;  // SinActionModel*

// BattleActionSystemAbilityDetail / BattleActionSystemAbility fields (verified 2026-12-04)
constexpr size_t kSysAbilityActivatedListOff = 0x10; // List<BattleActionSystemAbility>
constexpr size_t kSysAbilityDestroyedOff     = 0x58; // bool _destroyed

// ActionSlotModel / SkillModel / SkillDataModel fields (verified on 2026-11-26 build)
constexpr size_t kActionSlotIndexOffset    = 0x28;  // ActionSlotModel._slotIndex (int32)
constexpr size_t kSkillModelSkillDataOff   = 0x10;  // SkillModel._skillData (SkillDataModel*)
constexpr size_t kSkillModelOverrideDuel   = 0x69;  // SkillModel.overrideCanDuel (Nullable<bool>: +0 hasValue, +1 value)
constexpr size_t kSkillDataCanDuelOffset   = 0x134; // SkillDataModel.canDuel (12B ObscuredBool)

// BattleUI Operation slot sync offsets (verified on 2026-11-26 build)
constexpr size_t kUnityCachedPtrOffset     = 0x10;  // MonoBehaviour native m_CachedPtr != 0
constexpr size_t kBattleUIRootBasicCtrlOff = 0x20;  // BattleUI.BattleUIRoot._basicUIController
constexpr size_t kBasicUICtrlNewOpCtrlOff  = 0x20;  // BattleUI.UIRoot.BattleBasicUIController._newOperationController
constexpr size_t kNewOpSlotFirstSinOff     = 0x40;  // BattleUI.Operation.NewOperationSinActionSlot._firstSinSlot
constexpr size_t kNewOpSlotPortraitOff     = 0x48;  // BattleUI.Operation.NewOperationSinActionSlot._portraitSlot
constexpr size_t kNewOpPortraitViewOff     = 0x1B0; // BattleUI.Operation.NewOperationPortraitSlot._view (BattleUnitView*)

// CoinModel fields (verified on 2026-11-26 build)
constexpr size_t kCoinIsDestroyedOffset    = 0x10;  // bool
constexpr size_t kCoinIsUsableInDuelOff    = 0x11;  // bool
constexpr size_t kCoinIsActiveOffset       = 0x30;  // bool
constexpr size_t kCoinScaleOffset          = 0x38;  // int32
constexpr size_t kCoinOperatorTypeOffset   = 0x40;  // OPERATOR_TYPE: 0=ADD, 1=SUB, 2=MUL, 3=NONE

// IL2CPP List<T> & Array<T> layout (64-bit)
constexpr size_t kListItemsOffset          = 0x10;
constexpr size_t kListSizeOffset           = 0x18;
constexpr size_t kArrayLengthOffset        = 0x18;
constexpr size_t kArrayElementsOffset      = 0x20;  // 8 bytes per ref element
constexpr size_t kMaxSafeListElements      = 512;

// BuffModel / BuffStaticData layout
constexpr size_t kBuffModelKeywordOffset   = 0x10;
constexpr size_t kBuffModelMaxStackOffset  = 0x14;  // 16B obfuscated int
constexpr size_t kBuffModelMaxTurnOffset   = 0x24;  // 16B obfuscated int
constexpr size_t kBuffModelStackOffset     = 0x34;  // 16B obfuscated int
constexpr size_t kBuffModelTurnOffset      = 0x44;  // 16B obfuscated int
constexpr size_t kBuffModelActivatedOffset = 0x54;  // plain bool
constexpr size_t kBuffModelStaticDataOff   = 0x68;  // BuffStaticData* _buffData
constexpr size_t kBuffStaticDataIdOffset   = 0x18;  // Il2CppString* id

// UnitStatusModel layout (16B obfuscated int)
constexpr size_t kStatusMaxHpOffset        = 0x11C;
constexpr size_t kStatusHpOffset           = 0x148;
constexpr size_t kStatusMpOffset           = 0x158;  // Sanity / SP in [-45, +45]
constexpr int32_t kMinSp                   = -45;
constexpr int32_t kMaxSp                   = 45;

// StageController fields (verified on 2026-11-26 build)
constexpr size_t kStageModularModuleOffset = 0x10;  // != nullptr => IsModularStageActive (SchemaCraft / Limtochess)
constexpr size_t kStageAllowedActionOffset = 0x50;  // bool _isAllowedPlayerAction
constexpr size_t kStagePhaseOffset         = 0x80;  // STAGE_PHASE (_phase == 0xB => WAIT_COMMAND)
constexpr int32_t kCommandPhaseStateValue  = 0x0B;
constexpr size_t kStageCurrentRoundOffset  = 0x88;  // 16B ObscuredInt _currentRound
constexpr size_t kStageModelOffset         = 0x98;

// Limtochess.LimtoSceneController fields
constexpr size_t kLimtoUnityPtrOffset      = 0x10;  // Unity native ptr != 0
constexpr size_t kLimtoBattleOptionsOffset = 0x60;  // _battleOptions (0x58 is _battleSceneLoad: AsyncOperation)

// SinManager fields
constexpr size_t kSinMgrSortingSinListOff  = 0x18;  // List<SinActionModel>
constexpr size_t kSinMgrAutoSelectOffset   = 0x28;  // AutoTargetManager*
constexpr size_t kSinMgrBattleObjMgrOffset = 0x50;  // BattleObjectManager*
constexpr size_t kSinMgrIsAutoSelectingOff = 0x90;  // bool

// Game enum values (verified from TD[20095] DEFENSE_TYPE & OPERATOR_TYPE)
constexpr int32_t kDefenseTypeNone         = 0;
constexpr int32_t kDefenseTypeGuard        = 1;
constexpr int32_t kDefenseTypeEvade        = 2;
constexpr int32_t kDefenseTypeCounter      = 3;
constexpr int32_t kDefenseTypeAttack       = 4;
constexpr int32_t kDefenseTypeNonAction    = 5;

constexpr int32_t kOperatorAdd             = 0;
constexpr int32_t kOperatorSub             = 1;
constexpr int32_t kOperatorMul             = 2;
constexpr int32_t kOperatorNone            = 3;

constexpr int32_t kStageBattleNormal       = 0;
constexpr int32_t kStageBattleAbnormality  = 1;

// Diagnostic-only 2026-11-26 RVAs (NEVER used as primary call targets!)
constexpr uint32_t kDiagRvaSelectByWinRate = 0x03697FE0u;  // SinManager/AutoTargetManager.SelectByWinRate
constexpr uint32_t kDiagRvaSelectByMaxDmg  = 0x036982A0u;  // SinManager/AutoTargetManager.SelectByMaxDmg
constexpr uint32_t kDiagRvaDeselectAllSin  = 0x036928A0u;  // SinManager.DeselectAllSin
constexpr uint32_t kDiagRvaSinGetCurrSpeed = 0x018AA6F0u;  // SinActionModel.GetCurrentSpeed
constexpr uint32_t kDiagRvaUnitIsAlly      = 0x0182C8B0u;  // BattleUnitModel.IsAlly
constexpr uint32_t kDiagRvaUnitIsOpponent  = 0x0182C970u;  // BattleUnitModel.IsOpponent
constexpr uint32_t kDiagRvaUnitGetBuffList = 0x018448E0u;  // BattleUnitModel.GetBuffList
constexpr uint32_t kDiagRvaSkillGetDefType = 0x018B6D30u;  // SkillModel.GetDefenseType
constexpr uint32_t kDiagRvaActionGetDefTyp = 0x01817090u;  // BattleActionModel.GetDefenseType
constexpr uint32_t kDiagRvaUnitGetDefSkId  = 0x01832D70u;  // BattleUnitModel.GetDefaultDefenseSkillID
constexpr uint32_t kDiagRvaBomGetModelList = 0x00EB71A0u;  // BattleObjectManager.GetModelList
constexpr uint32_t kDiagRvaBomGetView      = 0x00EB9E30u;  // BattleObjectManager.GetView
constexpr uint32_t kDiagRvaSinMgrGetOrders = 0x0368A830u;  // SinManager.GetInstancesInOrder
constexpr uint32_t kDiagRvaSinMgrUpdTarget = 0x03693210u;  // SinManager.UpdateAllPlayerTargets
constexpr uint32_t kDiagRvaUiRootGetNewOp  = 0x008E8150u;  // BattleUIRoot.get_NewOperationController
constexpr uint32_t kDiagRvaNewOpGetSlot    = 0x02C89950u;  // NewOperationController.GetSinActionSlot
constexpr uint32_t kDiagRvaSlotSetData     = 0x02C97850u;  // NewOperationSinActionSlot.SetData
constexpr uint32_t kDiagRvaSinSlotReveal   = 0x02C9BDE0u;  // NewOperationSinSlot.RevelEquipedDefEffect

}  // namespace verified_layout

// Dynamically resolved runtime bindings populated during fail-closed self-check.
// ALL methods are resolved at runtime via IL2CPP reflection (class + method + argc);
// RVAs are never hardcoded as primary call addresses.
struct GameBindings {
    Il2CppRuntime* runtime = nullptr;
    const Il2CppImage* assemblyCSharp = nullptr;

    // Resolved IL2CPP classes
    Il2CppClass* kBattleObjectManager  = nullptr;
    Il2CppClass* kBattleUnitModel      = nullptr;
    Il2CppClass* kActionSlotDetail     = nullptr;
    Il2CppClass* kActionSlotModel      = nullptr;
    Il2CppClass* kSinActionModel       = nullptr;
    Il2CppClass* kSinActionModelPlayer = nullptr;
    Il2CppClass* kUnitSinModel         = nullptr;
    Il2CppClass* kBattleActionModel    = nullptr;
    Il2CppClass* kSkillModel           = nullptr;
    Il2CppClass* kSkillDataModel       = nullptr;
    Il2CppClass* kCoinModel            = nullptr;
    Il2CppClass* kBuffDetail           = nullptr;
    Il2CppClass* kBuffModel            = nullptr;
    Il2CppClass* kBuffUniqueKeyword    = nullptr;
    Il2CppClass* kUnitKeyword          = nullptr;
    Il2CppClass* kSinManager           = nullptr;
    Il2CppClass* kAutoTargetManager    = nullptr;
    Il2CppClass* kStageController      = nullptr;
    Il2CppClass* kLimtoSceneController = nullptr;
    Il2CppClass* kBattleUIRoot         = nullptr;
    Il2CppClass* kBattleBasicUIController = nullptr;
    Il2CppClass* kNewOperationController  = nullptr;
    Il2CppClass* kNewOperationSinActionSlot = nullptr;
    Il2CppClass* kNewOperationPortraitSlot  = nullptr;
    Il2CppClass* kNewOperationSinSlot       = nullptr;

    // Dynamically resolved (or verified-fallback) field offsets
    size_t offBomUnitList             = verified_layout::kBomUnitListOffset;
    size_t offUnitDataModel           = verified_layout::kUnitDataModelOffset;
    size_t offUnitActionSlotDetail    = verified_layout::kUnitActionSlotDetailOff;
    size_t offUnitBuffDetail          = verified_layout::kUnitBuffDetailOffset;
    size_t offUnitStatusModel         = verified_layout::kUnitStatusModelOffset;
    size_t offSinUnitModel            = verified_layout::kSinUnitModelOffset;
    size_t offSinKeptDefenseSin       = verified_layout::kSinKeptDefenseSinOffset;
    size_t offSinCurrentSinList       = verified_layout::kSinCurrentSinListOffset;
    size_t offSinReplacedByDefense    = verified_layout::kSinReplacedByDefOffset;
    size_t offSinActionSlot           = verified_layout::kSinActionSlotOffset;
    size_t offSinCurrentBattleAction  = verified_layout::kSinCurrentBattleActOff;
    size_t offSinMgrSortingSinList    = verified_layout::kSinMgrSortingSinListOff;
    size_t offSinMgrBattleObjMgr      = verified_layout::kSinMgrBattleObjMgrOffset;
    size_t offActionSlotIndex         = verified_layout::kActionSlotIndexOffset;
    size_t offSkillData               = verified_layout::kSkillModelSkillDataOff;
    size_t offSkillOverrideCanDuel    = verified_layout::kSkillModelOverrideDuel;
    size_t offSkillDataCanDuel        = verified_layout::kSkillDataCanDuelOffset;
    size_t offBattleUIRootBasicCtrl   = verified_layout::kBattleUIRootBasicCtrlOff;
    size_t offBasicUICtrlNewOpCtrl    = verified_layout::kBasicUICtrlNewOpCtrlOff;
    size_t offNewOpSlotFirstSin       = verified_layout::kNewOpSlotFirstSinOff;
    size_t offNewOpSlotPortrait       = verified_layout::kNewOpSlotPortraitOff;
    size_t offNewOpPortraitView       = verified_layout::kNewOpPortraitViewOff;

    // Optional enum value -> name tables built via reflection
    std::unordered_map<int32_t, std::string> buffKeywordNames;
    std::unordered_map<int32_t, std::string> unitKeywordNames;

    // BattleObjectManager verified methods
    ResolvedMethod bomOnRoundStartModel;     // argc 1
    ResolvedMethod bomOnBattleStartModel;    // argc 1
    ResolvedMethod bomOnBattleEndModel;      // argc 1
    ResolvedMethod bomOnDestroy;             // argc 0
    ResolvedMethod bomGetAliveList;
    ResolvedMethod bomGetAliveUnitModels;
    ResolvedMethod bomGetModelList;          // GetModelList(), argc 0 -> List<BattleUnitModel>
    ResolvedMethod bomGetView;               // GetView(BattleUnitModel), argc 1 -> BattleUnitView
    ResolvedMethod bomGetAliveAllyExceptSelf;
    ResolvedMethod bomGetAliveViewList;
    ResolvedMethod bomGetUnitDataModelList;

    // BattleUnitModel / UnitModel verified methods
    ResolvedMethod unitGetSkillList;
    ResolvedMethod unitIsAlly;
    ResolvedMethod unitIsOpponent;
    ResolvedMethod unitIsAllyButNotAssistance;
    ResolvedMethod unitGetOpponentFaction;
    ResolvedMethod unitHasUnitKeyword;
    ResolvedMethod unitHasSynergyKeyword;
    ResolvedMethod unitHasSkillAsDefaultSkill;
    ResolvedMethod unitHasSkillAsDefaultSkillIncludeDefenseSkill;
    ResolvedMethod unitHasSkillWithOperator;
    ResolvedMethod unitGetBuffList;
    ResolvedMethod unitGetActivatedBuffModels;
    ResolvedMethod unitIsAliveOnBattleField;
    ResolvedMethod unitIsDead;
    ResolvedMethod unitIsBreak;
    ResolvedMethod unitIsPanic;
    ResolvedMethod unitIsActionable;
    ResolvedMethod unitIsUncontrollable;
    ResolvedMethod unitGetHp;
    ResolvedMethod unitGetMaxHp;
    ResolvedMethod unitGetMp;
    ResolvedMethod unitGetInstanceId;
    ResolvedMethod unitGetUnitId;
    ResolvedMethod unitGetOriginUnitId;
    ResolvedMethod unitGetLevel;             // BattleUnitModel.GetLevel() (plain int; NOT get_Level!)
    ResolvedMethod unitGetDefense;           // BattleUnitModel.GetDefense(ref int, ref int)
    ResolvedMethod unitGetFaction;
    ResolvedMethod unitGetDefaultDefenseSkillId; // GetDefaultDefenseSkillID(int), argc 1

    // BuffModel verified methods (NEVER query non-existent get_Stack)
    ResolvedMethod buffGetStack;             // argc 1
    ResolvedMethod buffGetCurrentStack;      // argc 0
    ResolvedMethod buffGetTotalStack;        // argc 0
    ResolvedMethod buffGetTurn;              // argc 1
    ResolvedMethod buffGetCurrentTurn;       // argc 0
    ResolvedMethod buffGetMainKeyword;       // argc 0 -> BUFF_UNIQUE_KEYWORD int32
    ResolvedMethod buffGetKeywordList;       // argc 0
    ResolvedMethod buffGetMaxStack;          // argc 0
    ResolvedMethod buffIsStackValid;         // argc 1

    // SkillModel & CoinModel verified methods
    ResolvedMethod skillGetDefenseType;      // argc 0 -> DEFENSE_TYPE (4=Attack,1=Guard,2=Evade,3=Counter)
    ResolvedMethod skillGetID;               // argc 0
    ResolvedMethod skillGetTier;             // GetSkillTier(), argc 0
    ResolvedMethod skillGetAttributeType;    // GetAttributeType(), argc 0
    ResolvedMethod skillGetDefaultPower;     // GetSkillDefaultPower(), argc 0
    ResolvedMethod skillGetLevelCorrection;  // GetSkillLevelCorrection(), argc 0
    ResolvedMethod skillGetCoinList;         // get_CoinList(), argc 0
    ResolvedMethod skillGetCoinNum;          // GetCoinNum(), argc 0
    ResolvedMethod skillIsSkillValid;        // IsSkillValid(), argc 0
    ResolvedMethod skillCanUseSkill;         // CanUseSkill(BattleUnitModel), argc 1
    ResolvedMethod skillIsAttack;            // IsAttack(), argc 0
    ResolvedMethod skillIsDefense;           // IsDefense(), argc 0
    ResolvedMethod coinGetScale;             // CoinModel.GetScale(), argc 0
    ResolvedMethod coinGetOperatorType;      // CoinModel.GetOperatorType(), argc 0

    // UnitSinModel verified methods
    ResolvedMethod unitSinGetSkill;          // UnitSinModel.GetSkill(), argc 0
    ResolvedMethod unitSinGetSkillId;        // UnitSinModel.get_SkillID(), argc 0
    ResolvedMethod unitSinGetSinOption;      // UnitSinModel.get_SinOption(), argc 0
    ResolvedMethod unitSinIsCostedSin;       // UnitSinModel.IsCostedSin(), argc 0

    // BattleActionModel verified methods
    ResolvedMethod battleActionGetSinAction;          // get_SinAction(), argc 0
    ResolvedMethod battleActionGetModel;              // get_Model(), argc 0
    ResolvedMethod battleActionGetSkill;              // get_Skill(), argc 0
    ResolvedMethod battleActionGetMainTargetSinAction;// GetMainTargetSinAction(), argc 0

    // SinActionModel & SinActionModel_Player verified methods
    ResolvedMethod sinGetCurrentSpeed;                // GetCurrentSpeed(), argc 0
    ResolvedMethod sinGetActionSlot;                  // get_actionSlot(), argc 0
    ResolvedMethod sinGetCurrentBattleAction;         // get_CurrentBattleAction(), argc 0
    ResolvedMethod sinGetActionListTargetingThisSlot; // GetActionListTargetingThisSlot(), argc 0
    ResolvedMethod sinGetReplacedSinByDefenseSkill;   // GetReplacedSinByDefenseSkill(), argc 0

    // Pinned write-path methods on SinActionModel_Player / SinActionModel / SinManager / AutoTargetManager
    ResolvedMethod sinDeSelectSin;                    // SinActionModel_Player.DeSelectSin(), argc 0
    ResolvedMethod sinSelectSin1;                     // SinActionModel_Player.SelectSin(UnitSinModel), argc 1
    ResolvedMethod sinSelectSin2;                     // SinActionModel.SelectSin(UnitSinModel, SinActionModel), argc 2
    ResolvedMethod sinEquipDefenseSin;                // SinActionModel_Player.EquipDefenseSin(), argc 0
    ResolvedMethod sinUnEquipDefenseSin;              // SinActionModel_Player.UnEquipDefenseSin(bool, bool), argc 2
    ResolvedMethod sinIsAlreadyEquipedDefense;        // SinActionModel_Player.IsAlreadyEquipedDefense(), argc 0

    ResolvedMethod sinMgrGetAutoSelect;               // SinManager.get_autoSelect(), argc 0
    ResolvedMethod sinMgrGetSortingSinActionList;     // SinManager.get_SortingSinActionList(), argc 0
    ResolvedMethod sinMgrGetInstancesInOrder;         // SinManager.GetInstancesInOrder(), argc 0
    ResolvedMethod sinMgrUpdateAllPlayerTargets;      // SinManager.UpdateAllPlayerTargets(List<int>), argc 1
    ResolvedMethod sinMgrDeselectAllSin;              // SinManager.DeselectAllSin(bool), argc 1
    ResolvedMethod sinMgrCancelAutoSelect;            // SinManager.CancelAutoSelect(), argc 0
    ResolvedMethod sinMgrSelectWithIdxs;              // SinManager.SelectWithIdxs(List<int>, List<SinActionModel>), argc 2
    ResolvedMethod autoTargetInit;                    // AutoTargetManager.Init(), argc 0

    // BattleUI Operation slot sync methods
    ResolvedMethod battleUIRootGetNewOpCtrl;          // BattleUI.BattleUIRoot.get_NewOperationController(), argc 0
    ResolvedMethod newOpCtrlGetSinActionSlot;         // NewOperationController.GetSinActionSlot(SinActionModel), argc 1
    ResolvedMethod newOpSinActionSlotSetData;         // NewOperationSinActionSlot.SetData(SinActionModel, BattleUnitView, bool), argc 3
    ResolvedMethod newOpSinSlotRevealDefEffect;       // NewOperationSinSlot.RevelEquipedDefEffect(), argc 0

    // P-key AutoTargetManager entry points (REQUIRED for hook installation)
    ResolvedMethod autoSelectByWinRate;               // SinManager/AutoTargetManager.SelectByWinRate(), argc 0
    ResolvedMethod autoSelectByMaxDmg;                // SinManager/AutoTargetManager.SelectByMaxDmg(), argc 0

    // StageController & Limtochess.LimtoSceneController gate/mode methods
    ResolvedMethod stageIsAllowedPlayerAction;        // StageController.IsAllowedPlayerAction(bool), argc 1
    ResolvedMethod stageIsAbnormalityBattle;          // StageController.IsAbnormalityBattle(), argc 0
    ResolvedMethod stageGetIsModularStageActive;      // StageController.get_IsModularStageActive(), argc 0
    ResolvedMethod stageGetPhase;                     // StageController.get_Phase(), argc 0
    ResolvedMethod limtoGetIsBattleActive;            // LimtoSceneController.get_IsBattleActive(), argc 0

    // Write path (apply.cpp) availability. Each write method is resolved with ONE pinned
    // argc (see selfcheck.cpp). If any is missing or has another argc, the write path is
    // disabled: hooks stay installed, every turn goes native, and UI marks rules degraded.
    bool writePathAvailable = false;
    std::string writePathDisabledReason;
    bool uiSyncAvailable = false;
    std::string uiSyncDisabledReason;
    bool requiredBindingsValid = false;
};

// Ephemeral handle tying a pure Snapshot SlotId back to live IL2CPP game objects.
// Strictly valid ONLY synchronously inside the single game-thread P-key hook call.
struct RuntimeSlotHandle {
    int slotId = -1;
    uint64_t ownerInstanceId = 0;
    int ownerPersonalityId = 0;
    bool isAlly = false;
    int slotIndexInUnit = 0;
    int sideOrdinal = -1;

    void* sinActionModel = nullptr;
    void* unitModel = nullptr;
    void* actionSlot = nullptr;
    void* currentBattleAction = nullptr;
    void* defenseSkillModel = nullptr;
    void* keptDefenseUnitSin = nullptr;  // UnitSinModel* at SinActionModel + 0x20
    std::vector<void*> availableSkillModels;
    std::vector<void*> availableUnitSins;  // Parallel to availableSkillModels (nullptr for defense entry)
};

// Complete read-only capture output for one P-key invocation.
struct CaptureContext {
    Snapshot snapshot;
    std::vector<RuntimeSlotHandle> mySlotHandles;
    std::vector<RuntimeSlotHandle> enemySlotHandles;
    void* battleObjectManager = nullptr;
    void* stageController = nullptr;
    void* sinManager = nullptr;
    bool gatePassed = false;
    bool schemaBuildMode = false;
    bool valid = false;
    std::string failureReason;
    std::string statusUtf8;

    const RuntimeSlotHandle* FindMySlotHandle(int slotId) const noexcept {
        for (const auto& h : mySlotHandles) {
            if (h.slotId == slotId) {
                return &h;
            }
        }
        return nullptr;
    }

    const RuntimeSlotHandle* FindEnemySlotHandle(int slotId) const noexcept {
        for (const auto& h : enemySlotHandles) {
            if (h.slotId == slotId) {
                return &h;
            }
        }
        return nullptr;
    }
};

// ---------------------------------------------------------------------------
// 3-Layer Safe Singleton Acquisition (singleton_capture.cpp)
// ---------------------------------------------------------------------------
bool InstallSingletonCaptureHooks(const GameBindings& bindings);
void RemoveSingletonCaptureHooks();
void* AcquireBattleObjectManager(const GameBindings& bindings);
void* AcquireStageController(const GameBindings& bindings);
void* AcquireSinManager(const GameBindings& bindings);
void* AcquireBattleUIRoot(const GameBindings& bindings);
void InvalidateCapturedBattleObjectManager();
bool IsBattleObjectManagerActive();

// ---------------------------------------------------------------------------
// Safe Game State Readers (Hard Boundary #2: ONLY src/state/* reads memory)
// ---------------------------------------------------------------------------
bool SafeReadIl2CppListRefs(const void* listObj,
                            std::vector<void*>& outItems,
                            size_t maxItems = verified_layout::kMaxSafeListElements);

bool SafeReadObfuscatedInt16(const void* structAddr, int32_t& outValue) noexcept;
bool SafeReadObfuscatedBool12(const void* structAddr, bool& outValue) noexcept;

// Entry gate & mode checks (battle_reader.cpp)
bool CheckAutoSelectCommandPhaseGate(void* autoTargetMgr, const GameBindings& bindings);
bool DetectSchemaBuildMode(void* autoTargetMgr, const GameBindings& bindings);
bool ReadAliveBattleUnits(void* battleObjMgr,
                          const GameBindings& bindings,
                          std::vector<void*>& outUnits);
bool ReadBattleUnitView(void* unitModel,
                        void* referenceAllyUnit,
                        uint64_t assignedInstanceId,
                        const GameBindings& bindings,
                        UnitView& outUnit);
bool ReadUnitSinActionModels(void* unitModel,
                             const GameBindings& bindings,
                             std::vector<void*>& outSinActions);
bool ReadSortingSinActionList(void* sinManager,
                              const GameBindings& bindings,
                              std::vector<void*>& outSinActions);

// Buff reader (buff_reader.cpp)
bool ReadUnitBuffs(void* unitModel,
                   const GameBindings& bindings,
                   std::vector<BuffView>& outBuffs);

// Skill & UnitSin reader (skill_reader.cpp)
bool ReadSkillView(void* skillModel,
                   int slotIndex,
                   void* ownerUnitModel,
                   const GameBindings& bindings,
                   SkillView& outSkill);
bool ReadSinActionSkills(void* sinActionModel,
                         void* ownerUnitModel,
                         const GameBindings& bindings,
                         std::vector<SkillView>& outSkills,
                         int& outDefenseSkillIndex,
                         std::vector<void*>& outRawSkills,
                         std::vector<void*>& outRawUnitSins,
                         void*& outDefenseSkillModel,
                         void*& outKeptDefenseUnitSin);
bool ReadUnitSkills(void* unitModel,
                    const GameBindings& bindings,
                    std::vector<SkillView>& outSkills,
                    int& outDefenseSkillIndex,
                    std::vector<void*>& outRawSkills,
                    void*& outDefenseSkillModel);

// Enemy intent & threat index reader (intent_reader.cpp)
bool ReadEnemyIntentsAndThreatIndex(const GameBindings& bindings,
                                    CaptureContext& inOutCtx);

// Top-level snapshot builder (snapshot_builder.cpp)
bool BuildTurnSnapshot(void* autoTargetMgr,
                       const GameBindings& bindings,
                       CaptureContext& outCtx);

}  // namespace smartp
