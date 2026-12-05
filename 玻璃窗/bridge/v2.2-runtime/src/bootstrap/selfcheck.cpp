#include "smartp/bootstrap.h"

#include "smartp/log.h"
#include "smartp/platform.h"
#include "smartp/safe_call.h"
#include "smartp/x64_hook.h"

#include <chrono>
#include <filesystem>
#include <iomanip>
#include <sstream>
#include <system_error>
#include <thread>

namespace smartp {

namespace {

// On-disk size of the verified 2026-11-26 GameAssembly.dll. RVA cross-checks only run
// when the loaded module's file matches it; a mismatch is a warning, never a gate.
constexpr uintmax_t kVerifiedGameAssemblyFileSize = 175735296ull;
bool g_diagBuildMatches = false;

std::string HexRva(uint32_t rva) {
    std::ostringstream oss;
    oss << "0x" << std::hex << std::uppercase << rva;
    return oss.str();
}

void LogDiagnosticRvaCrossCheck(const char* label,
                                const ResolvedMethod& m,
                                uint32_t diagRva20261126) {
    if (!g_diagBuildMatches || !m.IsValid() || diagRva20261126 == 0) {
        return;
    }
    if (m.rva == diagRva20261126) {
        LogInfo("selfcheck",
                std::string("RVA cross-check MATCH for ") + label + ": " + HexRva(m.rva));
    } else {
        LogWarn("selfcheck",
                std::string("RVA cross-check MISMATCH for ") + label + ": runtime=" + HexRva(m.rva) +
                    " (2026-11-26 ref=" + HexRva(diagRva20261126) + "); runtime reflection stays authoritative");
    }
}

bool CheckPrologueRelocatable(const ResolvedMethod& m, std::string& outReason) {
    if (!m.IsValid()) {
        outReason = "unresolved method pointer";
        return false;
    }
    const auto* code = reinterpret_cast<const uint8_t*>(m.methodPointer);
    if (!IsExecutablePtr(code)) {
        outReason = "methodPointer is not executable";
        return false;
    }

    uint8_t prologue[32] = {};
    if (!SafeReadBytes(code, prologue, sizeof(prologue))) {
        outReason = "SEH fault reading method prologue";
        return false;
    }

    // Verify at least 5 bytes (near E9 rel32 relay) decode cleanly without RIP-relative or branches.
    size_t offset = 0;
    while (offset < 5) {
        const DecodedInsn insn = DecodeX64Insn(prologue + offset, sizeof(prologue) - offset);
        if (!insn.valid || insn.length == 0) {
            outReason = "x64 decode failed at prologue+" + std::to_string(offset);
            return false;
        }
        if (!insn.IsSafeToRelocate()) {
            outReason = "non-relocatable instruction at prologue+" + std::to_string(offset);
            return false;
        }
        offset += insn.length;
    }
    return true;
}

Il2CppClass* FindClassAcrossNamespaces(Il2CppRuntime& rt,
                                       const char* const* namespaces,
                                       size_t nsCount,
                                       const char* className) {
    for (size_t i = 0; i < nsCount; ++i) {
        Il2CppClass* cls = rt.FindClass(namespaces[i], className, "Assembly-CSharp.dll");
        if (cls != nullptr) {
            return cls;
        }
    }
    return nullptr;
}

// Discovers SinManager/AutoTargetManager (the true P-key callee invoked by SetWinRateToggle/SetDamageToggle).
// NEVER falls back to the inlined 0-caller SinManager.AutoSelectByWinRate/AutoSelectByMaxDmg!
Il2CppClass* DiscoverAutoTargetManagerClass(Il2CppRuntime& rt,
                                            Il2CppClass* kSinManager,
                                            const ResolvedMethod& sinMgrGetAutoSelect,
                                            ResolvedMethod& outWinRate,
                                            ResolvedMethod& outMaxDmg) {
    Il2CppClass* candidate = nullptr;

    // 1. Direct nested-type lookup on SinManager: SinManager/AutoTargetManager
    if (kSinManager != nullptr) {
        candidate = rt.FindNestedClass(kSinManager, "AutoTargetManager");
        if (candidate != nullptr) {
            LogInfo("selfcheck", "P-key owner class found via FindNestedClass(SinManager, AutoTargetManager)");
        }
    }

    // 2. Return-type lookup from SinManager.get_autoSelect()
    if (candidate == nullptr && sinMgrGetAutoSelect.IsValid()) {
        candidate = rt.ClassFromMethodReturnType(sinMgrGetAutoSelect.methodInfo);
        if (candidate != nullptr) {
            LogInfo("selfcheck",
                    "P-key owner class found via SinManager.get_autoSelect return type: " +
                        rt.ClassNameOf(candidate));
        }
    }

    if (candidate != nullptr) {
        ResolvedMethod win = rt.FindMethod(candidate, "SelectByWinRate", 0);
        ResolvedMethod dmg = rt.FindMethod(candidate, "SelectByMaxDmg", 0);
        if (win.IsValid() && dmg.IsValid()) {
            outWinRate = win;
            outMaxDmg = dmg;
            return candidate;
        }
        LogWarn("selfcheck",
                "Candidate P-key owner class " + rt.ClassNameOf(candidate) +
                    " lacked SelectByWinRate/SelectByMaxDmg (argc=0); trying full class scan.");
    }

    // 3. Robust full-image enumeration fallback: require unique match declaring SelectByWinRate + SelectByMaxDmg.
    if (!rt.Api().HasClassEnumeration()) {
        LogError("selfcheck",
                 "P-key owner class not found via nested/return type, and il2cpp_image_get_class_count/get_class "
                 "are unavailable; fail closed.");
        return nullptr;
    }

    std::string diag;
    const std::vector<Il2CppClass*> candidates = rt.FindClassesDeclaringMethods(
        nullptr, {"SelectByWinRate", "SelectByMaxDmg"}, 200000, &diag);
    LogInfo("selfcheck", "P-key owner class enumeration: " + diag);

    if (candidates.size() != 1) {
        std::string names;
        for (Il2CppClass* c : candidates) {
            if (!names.empty()) {
                names += ", ";
            }
            names += rt.ClassNameOf(c);
        }
        LogError("selfcheck",
                 "P-key owner class enumeration found " + std::to_string(candidates.size()) +
                     " candidate(s) (need exactly 1); fail closed. Candidates: [" + names + "]");
        return nullptr;
    }

    Il2CppClass* cls = candidates.front();
    ResolvedMethod win = rt.FindMethod(cls, "SelectByWinRate", 0);
    ResolvedMethod dmg = rt.FindMethod(cls, "SelectByMaxDmg", 0);
    if (!win.IsValid() || !dmg.IsValid()) {
        LogError("selfcheck",
                 "P-key owner class " + rt.ClassNameOf(cls) +
                     " matched by name, but SelectByWinRate/SelectByMaxDmg with argc=0 did not resolve; fail closed.");
        return nullptr;
    }
    outWinRate = win;
    outMaxDmg = dmg;
    LogInfo("selfcheck", "P-key owner class found by enumeration (unique match): " + rt.ClassNameOf(cls));
    return cls;
}

void BuildEnumNameMap(Il2CppRuntime& rt,
                      Il2CppClass* enumClass,
                      std::unordered_map<int32_t, std::string>& outMap) {
    outMap.clear();
    if (enumClass == nullptr) {
        return;
    }
    const auto& api = rt.Api();
    if (api.runtime_class_init != nullptr) {
        SafeCallVoid1(reinterpret_cast<uintptr_t>(api.runtime_class_init), enumClass);
    }
    const std::vector<ResolvedField> fields = rt.EnumerateFields(enumClass);
    for (const auto& f : fields) {
        if (!f.IsValid() || !f.IsStatic() || f.name.empty() || f.name == "value__") {
            continue;
        }
        int32_t val = 0;
        if (rt.ReadStaticFieldValue(enumClass, f.fieldInfo, &val)) {
            outMap.emplace(val, f.name);
        }
    }
}

}  // namespace

SelfCheckOutcome RunRuntimeSelfCheck(Il2CppRuntime& runtime, GameBindings& outBindings) {
    SelfCheckOutcome outcome{};
    outBindings = GameBindings{};
    outBindings.runtime = &runtime;

    // -------------------------------------------------------------------------
    // Stage 1: Clean-room plaintext IL2CPP API resolution (all 22 required APIs)
    // -------------------------------------------------------------------------
    LogInfo("selfcheck", "Stage 1: resolving GameAssembly.dll IL2CPP exports...");
    Logger::Global().Flush();
    const bool rtInit = runtime.Initialize("GameAssembly.dll");
    outcome.il2cppReport = runtime.LastReport();
    outcome.il2cppApiOk = rtInit && outcome.il2cppReport.ok;

    if (!outcome.il2cppApiOk) {
        for (const auto& apiName : outcome.il2cppReport.missingApis) {
            outcome.missingRequired.push_back("il2cpp_api:" + apiName);
        }
        if (!outcome.il2cppReport.moduleFound) {
            outcome.missingRequired.push_back("module:GameAssembly.dll");
        }
        if (!outcome.il2cppReport.assemblyCSharpFound) {
            outcome.missingRequired.push_back("image:Assembly-CSharp.dll");
        }
        outcome.summary = "IL2CPP API self-check failed: " + outcome.il2cppReport.FormatSummary();
        LogError("selfcheck", outcome.summary);
        Logger::Global().Flush();
        return outcome;
    }

    // If injected early while the game is still booting, wait briefly for Assembly-CSharp to mount.
    runtime.AttachCurrentThread();
    outBindings.assemblyCSharp = runtime.GetAssemblyCSharpImage();
    for (int waitIdx = 0; outBindings.assemblyCSharp == nullptr && waitIdx < 40; ++waitIdx) {
        std::this_thread::sleep_for(std::chrono::milliseconds(250));
        runtime.AttachCurrentThread();
        outBindings.assemblyCSharp = runtime.GetAssemblyCSharpImage();
    }
    if (outBindings.assemblyCSharp == nullptr) {
        outcome.il2cppApiOk = false;
        outcome.missingRequired.push_back("image:Assembly-CSharp.dll");
        outcome.summary = "IL2CPP Assembly-CSharp.dll image not ready after wait; fail closed.";
        LogError("selfcheck", outcome.summary);
        Logger::Global().Flush();
        return outcome;
    }
    LogInfo("selfcheck", "Stage 1 OK: 22/22 IL2CPP exports & Assembly-CSharp ready.");
    Logger::Global().Flush();

    // Diagnostic-only build fingerprint: RVA cross-checks run only on the verified build.
    {
        g_diagBuildMatches = false;
        std::error_code ec;
        const std::wstring& modPath = runtime.GameAssemblyModule().fullPath;
        const uintmax_t fileSize = modPath.empty() ? 0 : std::filesystem::file_size(modPath, ec);
        if (!ec && fileSize == kVerifiedGameAssemblyFileSize) {
            g_diagBuildMatches = true;
            LogInfo("selfcheck", "GameAssembly.dll matches the verified 2026-11-26 build size; RVA cross-checks enabled.");
        } else {
            LogWarn("selfcheck",
                    "GameAssembly.dll size " + (ec ? std::string("unknown") : std::to_string(fileSize)) +
                        " != verified 175735296; RVA cross-checks skipped (runtime reflection is authoritative).");
        }
    }

    // -------------------------------------------------------------------------
    // Stage 2: Resolve game classes via runtime IL2CPP reflection
    // -------------------------------------------------------------------------
    static constexpr const char* kStdNamespaces[] = {"", "Battle", "BattleUI", "BattleUI.Operation"};
    constexpr size_t kStdNsCount = sizeof(kStdNamespaces) / sizeof(kStdNamespaces[0]);

    auto resolveReqClass = [&](const char* name) -> Il2CppClass* {
        Il2CppClass* cls = FindClassAcrossNamespaces(runtime, kStdNamespaces, kStdNsCount, name);
        if (cls == nullptr) {
            outcome.missingRequired.push_back(std::string("class:") + name);
        }
        return cls;
    };

    outBindings.kBattleObjectManager  = resolveReqClass("BattleObjectManager");
    outBindings.kBattleUnitModel      = resolveReqClass("BattleUnitModel");
    outBindings.kBuffModel            = resolveReqClass("BuffModel");
    outBindings.kSkillModel           = resolveReqClass("SkillModel");
    outBindings.kSinActionModel       = resolveReqClass("SinActionModel");
    outBindings.kSinActionModelPlayer = resolveReqClass("SinActionModel_Player");
    outBindings.kUnitSinModel         = resolveReqClass("UnitSinModel");
    outBindings.kBattleActionModel    = resolveReqClass("BattleActionModel");
    outBindings.kSinManager           = resolveReqClass("SinManager");
    outBindings.kStageController      = resolveReqClass("StageController");

    // Supporting / SchemaCraft / BattleUI classes
    outBindings.kActionSlotDetail     = FindClassAcrossNamespaces(runtime, kStdNamespaces, kStdNsCount, "ActionSlotDetail");
    outBindings.kActionSlotModel      = FindClassAcrossNamespaces(runtime, kStdNamespaces, kStdNsCount, "ActionSlotModel");
    outBindings.kSkillDataModel       = FindClassAcrossNamespaces(runtime, kStdNamespaces, kStdNsCount, "SkillDataModel");
    outBindings.kCoinModel            = FindClassAcrossNamespaces(runtime, kStdNamespaces, kStdNsCount, "CoinModel");
    outBindings.kBuffDetail           = FindClassAcrossNamespaces(runtime, kStdNamespaces, kStdNsCount, "BuffDetail");
    outBindings.kBuffUniqueKeyword    = FindClassAcrossNamespaces(runtime, kStdNamespaces, kStdNsCount, "BUFF_UNIQUE_KEYWORD");
    if (outBindings.kBuffUniqueKeyword == nullptr) {
        outBindings.kBuffUniqueKeyword = runtime.FindClassAnyImage("", "BUFF_UNIQUE_KEYWORD");
    }
    outBindings.kUnitKeyword          = FindClassAcrossNamespaces(runtime, kStdNamespaces, kStdNsCount, "UNIT_KEYWORD");
    if (outBindings.kUnitKeyword == nullptr) {
        outBindings.kUnitKeyword = runtime.FindClassAnyImage("", "UNIT_KEYWORD");
    }
    outBindings.kLimtoSceneController = runtime.FindClass("Limtochess", "LimtoSceneController", "Assembly-CSharp.dll");
    if (outBindings.kLimtoSceneController == nullptr) {
        outBindings.kLimtoSceneController = runtime.FindClassAnyImage("Limtochess", "LimtoSceneController");
    }
    outBindings.kBattleUIRoot              = runtime.FindClass("BattleUI", "BattleUIRoot", "Assembly-CSharp.dll");
    outBindings.kBattleBasicUIController   = runtime.FindClass("BattleUI.UIRoot", "BattleBasicUIController", "Assembly-CSharp.dll");
    outBindings.kNewOperationController    = runtime.FindClass("BattleUI.Operation", "NewOperationController", "Assembly-CSharp.dll");
    outBindings.kNewOperationSinActionSlot = runtime.FindClass("BattleUI.Operation", "NewOperationSinActionSlot", "Assembly-CSharp.dll");
    outBindings.kNewOperationPortraitSlot  = runtime.FindClass("BattleUI.Operation", "NewOperationPortraitSlot", "Assembly-CSharp.dll");
    outBindings.kNewOperationSinSlot       = runtime.FindClass("BattleUI.Operation", "NewOperationSinSlot", "Assembly-CSharp.dll");

    if (outBindings.kBuffUniqueKeyword != nullptr) {
        BuildEnumNameMap(runtime, outBindings.kBuffUniqueKeyword, outBindings.buffKeywordNames);
        LogInfo("selfcheck",
                "Loaded BUFF_UNIQUE_KEYWORD enum map: " + std::to_string(outBindings.buffKeywordNames.size()) + " entries");
    }
    if (outBindings.kUnitKeyword != nullptr) {
        BuildEnumNameMap(runtime, outBindings.kUnitKeyword, outBindings.unitKeywordNames);
        LogInfo("selfcheck",
                "Loaded UNIT_KEYWORD enum map: " + std::to_string(outBindings.unitKeywordNames.size()) + " entries");
    }

    outcome.classesOk = (outBindings.kBattleObjectManager != nullptr &&
                         outBindings.kBattleUnitModel != nullptr &&
                         outBindings.kBuffModel != nullptr &&
                         outBindings.kSkillModel != nullptr &&
                         outBindings.kSinActionModel != nullptr &&
                         outBindings.kSinActionModelPlayer != nullptr &&
                         outBindings.kUnitSinModel != nullptr &&
                         outBindings.kBattleActionModel != nullptr &&
                         outBindings.kSinManager != nullptr &&
                         outBindings.kStageController != nullptr);

    // -------------------------------------------------------------------------
    // Stage 3: Resolve verified field offsets (cross-checked with 2026-11-26)
    // -------------------------------------------------------------------------
    auto syncFieldOffset = [&](Il2CppClass* cls, const char* fieldName, size_t& targetOffset) {
        if (cls == nullptr) {
            return;
        }
        const ResolvedField f = runtime.FindFieldInHierarchy(cls, fieldName);
        if (f.IsValid() && f.offset > 0) {
            if (f.offset != targetOffset) {
                LogInfo("selfcheck",
                        std::string("Field offset updated by reflection for ") + fieldName +
                            ": runtime=0x" + HexRva(static_cast<uint32_t>(f.offset)) +
                            " (ref=0x" + HexRva(static_cast<uint32_t>(targetOffset)) + ")");
            }
            targetOffset = f.offset;
        }
    };

    syncFieldOffset(outBindings.kBattleObjectManager, "_unitList", outBindings.offBomUnitList);
    syncFieldOffset(outBindings.kBattleUnitModel, "_unitDataModel", outBindings.offUnitDataModel);
    syncFieldOffset(outBindings.kBattleUnitModel, "_actionSlotDetail", outBindings.offUnitActionSlotDetail);
    syncFieldOffset(outBindings.kBattleUnitModel, "_buffDetail", outBindings.offUnitBuffDetail);
    syncFieldOffset(outBindings.kSinActionModel, "_unitModel", outBindings.offSinUnitModel);
    syncFieldOffset(outBindings.kSinActionModel, "_keptDefenseSin", outBindings.offSinKeptDefenseSin);
    syncFieldOffset(outBindings.kSinActionModel, "currentSinList", outBindings.offSinCurrentSinList);
    syncFieldOffset(outBindings.kSinActionModel, "_replacedSinByDefenseSkill", outBindings.offSinReplacedByDefense);
    syncFieldOffset(outBindings.kSinActionModel, "_actionSlot", outBindings.offSinActionSlot);
    syncFieldOffset(outBindings.kSinActionModel, "_currentBattleAction", outBindings.offSinCurrentBattleAction);
    syncFieldOffset(outBindings.kSinManager, "_sortingSinActionList", outBindings.offSinMgrSortingSinList);
    syncFieldOffset(outBindings.kSinManager, "_battleObjectManager", outBindings.offSinMgrBattleObjMgr);
    syncFieldOffset(outBindings.kActionSlotModel, "_slotIndex", outBindings.offActionSlotIndex);
    syncFieldOffset(outBindings.kSkillModel, "_skillData", outBindings.offSkillData);
    syncFieldOffset(outBindings.kSkillModel, "overrideCanDuel", outBindings.offSkillOverrideCanDuel);
    syncFieldOffset(outBindings.kSkillDataModel, "canDuel", outBindings.offSkillDataCanDuel);
    syncFieldOffset(outBindings.kBattleUIRoot, "_basicUIController", outBindings.offBattleUIRootBasicCtrl);
    syncFieldOffset(outBindings.kBattleBasicUIController, "_newOperationController", outBindings.offBasicUICtrlNewOpCtrl);
    syncFieldOffset(outBindings.kNewOperationSinActionSlot, "_firstSinSlot", outBindings.offNewOpSlotFirstSin);
    syncFieldOffset(outBindings.kNewOperationSinActionSlot, "_portraitSlot", outBindings.offNewOpSlotPortrait);
    syncFieldOffset(outBindings.kNewOperationPortraitSlot, "_view", outBindings.offNewOpPortraitView);

    // -------------------------------------------------------------------------
    // Stage 4: Resolve verified methods (exact names + arg counts from #36/#41/#43)
    // -------------------------------------------------------------------------
    auto resolveOpt = [&](Il2CppClass* cls, const char* name, int argc, uint32_t diagRva = 0) -> ResolvedMethod {
        if (cls == nullptr) {
            return ResolvedMethod{};
        }
        ResolvedMethod m = runtime.FindMethodInHierarchy(cls, name, argc);
        if (m.IsValid()) {
            LogDiagnosticRvaCrossCheck(name, m, diagRva);
        } else {
            outcome.missingOptional.push_back(runtime.ClassNameOf(cls) + "." + name);
        }
        return m;
    };

    auto resolveReq = [&](Il2CppClass* cls, const char* name, int argc, uint32_t diagRva = 0) -> ResolvedMethod {
        if (cls == nullptr) {
            outcome.missingRequired.push_back(std::string("method:") + name);
            return ResolvedMethod{};
        }
        ResolvedMethod m = runtime.FindMethodInHierarchy(cls, name, argc);
        if (m.IsValid()) {
            LogDiagnosticRvaCrossCheck(name, m, diagRva);
        } else {
            outcome.missingRequired.push_back(runtime.ClassNameOf(cls) + "." + name);
        }
        return m;
    };

    // BattleObjectManager (verified: OnRoundStart_Model/OnBattleStart_Model/OnBattleEnd_Model take 1 arg)
    outBindings.bomOnRoundStartModel    = resolveOpt(outBindings.kBattleObjectManager, "OnRoundStart_Model", 1);
    outBindings.bomOnBattleStartModel   = resolveOpt(outBindings.kBattleObjectManager, "OnBattleStart_Model", 1);
    outBindings.bomOnBattleEndModel     = resolveOpt(outBindings.kBattleObjectManager, "OnBattleEnd_Model", 1);
    outBindings.bomOnDestroy            = resolveOpt(outBindings.kBattleObjectManager, "OnDestroy", 0);
    outBindings.bomGetAliveList         = resolveOpt(outBindings.kBattleObjectManager, "GetAliveList", -1);
    outBindings.bomGetAliveUnitModels   = resolveOpt(outBindings.kBattleObjectManager, "GetAliveUnitModels", -1);
    outBindings.bomGetModelList         = resolveOpt(outBindings.kBattleObjectManager, "GetModelList", 0, verified_layout::kDiagRvaBomGetModelList);
    outBindings.bomGetView              = resolveOpt(outBindings.kBattleObjectManager, "GetView", 1, verified_layout::kDiagRvaBomGetView);
    outBindings.bomGetAliveAllyExceptSelf = resolveOpt(outBindings.kBattleObjectManager, "GetAliveAllyExceptSelf", -1);
    outBindings.bomGetAliveViewList     = resolveOpt(outBindings.kBattleObjectManager, "GetAliveViewList", -1);
    outBindings.bomGetUnitDataModelList = resolveOpt(outBindings.kBattleObjectManager, "GetUnitDataModelList", -1);

    if (!outBindings.bomGetAliveUnitModels.IsValid() && !outBindings.bomGetAliveList.IsValid()) {
        outcome.missingRequired.push_back("BattleObjectManager.GetAliveUnitModels|GetAliveList");
    }

    // BattleUnitModel / UnitModel (verified #36 names & arg counts)
    outBindings.unitGetSkillList          = resolveReq(outBindings.kBattleUnitModel, "GetSkillList", 0);
    outBindings.unitIsAlly                = resolveReq(outBindings.kBattleUnitModel, "IsAlly", 1, verified_layout::kDiagRvaUnitIsAlly);
    outBindings.unitIsOpponent            = resolveReq(outBindings.kBattleUnitModel, "IsOpponent", 1, verified_layout::kDiagRvaUnitIsOpponent);
    outBindings.unitIsAllyButNotAssistance = resolveOpt(outBindings.kBattleUnitModel, "IsAllyButNotAssistance", 1);
    outBindings.unitGetOpponentFaction    = resolveReq(outBindings.kBattleUnitModel, "GetOpponentFaction", 0);
    outBindings.unitHasUnitKeyword        = resolveOpt(outBindings.kBattleUnitModel, "HasUnitKeyword", -1);
    outBindings.unitHasSynergyKeyword     = resolveOpt(outBindings.kBattleUnitModel, "HasSynergyKeyword", -1);
    outBindings.unitHasSkillAsDefaultSkill = resolveOpt(outBindings.kBattleUnitModel, "HasSkillAsDefaultSkill", -1);
    outBindings.unitHasSkillAsDefaultSkillIncludeDefenseSkill =
        resolveOpt(outBindings.kBattleUnitModel, "HasSkillAsDefaultSkillIncludeDefenseSkill", -1);
    outBindings.unitHasSkillWithOperator  = resolveOpt(outBindings.kBattleUnitModel, "HasSkillWithOperator", -1);
    outBindings.unitGetBuffList           = resolveReq(outBindings.kBattleUnitModel, "GetBuffList", -1, verified_layout::kDiagRvaUnitGetBuffList);
    outBindings.unitGetActivatedBuffModels = resolveReq(outBindings.kBattleUnitModel, "GetActivatedBuffModels", 0);
    outBindings.unitIsAliveOnBattleField  = resolveReq(outBindings.kBattleUnitModel, "IsAliveOnBattleField", 0);
    outBindings.unitIsDead                = resolveOpt(outBindings.kBattleUnitModel, "IsDead", 0);
    outBindings.unitIsBreak               = resolveOpt(outBindings.kBattleUnitModel, "IsBreak", 0);
    outBindings.unitIsPanic               = resolveOpt(outBindings.kBattleUnitModel, "IsPanic", 0);
    outBindings.unitIsActionable          = resolveOpt(outBindings.kBattleUnitModel, "IsActionable", 0);
    outBindings.unitIsUncontrollable      = resolveOpt(outBindings.kBattleUnitModel, "IsUncontrollable", 0);
    outBindings.unitGetHp                 = resolveOpt(outBindings.kBattleUnitModel, "get_Hp", 0);
    outBindings.unitGetMaxHp              = resolveOpt(outBindings.kBattleUnitModel, "get_MaxHp", 0);
    outBindings.unitGetMp                 = resolveOpt(outBindings.kBattleUnitModel, "get_Mp", 0);
    outBindings.unitGetInstanceId         = resolveOpt(outBindings.kBattleUnitModel, "get_InstanceID", 0);
    outBindings.unitGetUnitId             = resolveOpt(outBindings.kBattleUnitModel, "GetUnitID", 0);
    outBindings.unitGetOriginUnitId       = resolveOpt(outBindings.kBattleUnitModel, "GetOriginUnitID", 0);
    outBindings.unitGetLevel              = resolveOpt(outBindings.kBattleUnitModel, "GetLevel", 0);
    outBindings.unitGetDefense            = resolveOpt(outBindings.kBattleUnitModel, "GetDefense", 2);
    outBindings.unitGetFaction            = resolveOpt(outBindings.kBattleUnitModel, "get_Faction", 0);
    outBindings.unitGetDefaultDefenseSkillId = resolveOpt(
        outBindings.kBattleUnitModel, "GetDefaultDefenseSkillID", 1, verified_layout::kDiagRvaUnitGetDefSkId);

    // BuffModel (verified: GetCurrentStack/GetCurrentTurn=0 args; GetStack/GetTurn/IsStackValid=1 arg)
    outBindings.buffGetStack        = resolveOpt(outBindings.kBuffModel, "GetStack", 1);
    outBindings.buffGetCurrentStack = resolveOpt(outBindings.kBuffModel, "GetCurrentStack", 0);
    outBindings.buffGetTotalStack   = resolveOpt(outBindings.kBuffModel, "GetTotalStack", 0);
    outBindings.buffGetTurn         = resolveOpt(outBindings.kBuffModel, "GetTurn", 1);
    outBindings.buffGetCurrentTurn  = resolveOpt(outBindings.kBuffModel, "GetCurrentTurn", 0);
    outBindings.buffGetMainKeyword  = resolveOpt(outBindings.kBuffModel, "GetMainKeyword", 0);
    outBindings.buffGetKeywordList  = resolveOpt(outBindings.kBuffModel, "GetKeywordList", 0);
    outBindings.buffGetMaxStack     = resolveOpt(outBindings.kBuffModel, "GetMaxStack", 0);
    outBindings.buffIsStackValid    = resolveOpt(outBindings.kBuffModel, "IsStackValid", 1);

    if (!outBindings.buffGetCurrentStack.IsValid() &&
        !outBindings.buffGetStack.IsValid() &&
        !outBindings.buffGetTotalStack.IsValid()) {
        outcome.missingRequired.push_back("BuffModel.GetCurrentStack|GetStack|GetTotalStack");
    }
    if (!outBindings.buffGetCurrentTurn.IsValid() && !outBindings.buffGetTurn.IsValid()) {
        outcome.missingRequired.push_back("BuffModel.GetCurrentTurn|GetTurn");
    }

    // SkillModel & CoinModel (verified #36 names)
    outBindings.skillGetDefenseType     = resolveReq(outBindings.kSkillModel, "GetDefenseType", 0, verified_layout::kDiagRvaSkillGetDefType);
    outBindings.skillGetID              = resolveReq(outBindings.kSkillModel, "GetID", 0);
    outBindings.skillGetTier            = resolveOpt(outBindings.kSkillModel, "GetSkillTier", 0);
    outBindings.skillGetAttributeType   = resolveOpt(outBindings.kSkillModel, "GetAttributeType", 0);
    outBindings.skillGetDefaultPower    = resolveReq(outBindings.kSkillModel, "GetSkillDefaultPower", 0);
    outBindings.skillGetLevelCorrection = resolveOpt(outBindings.kSkillModel, "GetSkillLevelCorrection", 0);
    outBindings.skillGetCoinList        = resolveReq(outBindings.kSkillModel, "get_CoinList", 0);
    outBindings.skillGetCoinNum         = resolveOpt(outBindings.kSkillModel, "GetCoinNum", 0);
    outBindings.skillIsSkillValid       = resolveOpt(outBindings.kSkillModel, "IsSkillValid", 0);
    outBindings.skillCanUseSkill        = resolveOpt(outBindings.kSkillModel, "CanUseSkill", 1);
    outBindings.skillIsAttack           = resolveOpt(outBindings.kSkillModel, "IsAttack", 0);
    outBindings.skillIsDefense          = resolveOpt(outBindings.kSkillModel, "IsDefense", 0);

    if (outBindings.kCoinModel != nullptr) {
        outBindings.coinGetScale        = resolveOpt(outBindings.kCoinModel, "GetScale", 0);
        outBindings.coinGetOperatorType = resolveOpt(outBindings.kCoinModel, "GetOperatorType", 0);
    }

    // UnitSinModel (verified #41)
    outBindings.unitSinGetSkill     = resolveReq(outBindings.kUnitSinModel, "GetSkill", 0);
    outBindings.unitSinGetSkillId   = resolveOpt(outBindings.kUnitSinModel, "get_SkillID", 0);
    outBindings.unitSinGetSinOption = resolveOpt(outBindings.kUnitSinModel, "get_SinOption", 0);
    outBindings.unitSinIsCostedSin  = resolveOpt(outBindings.kUnitSinModel, "IsCostedSin", 0);

    // BattleActionModel (verified #41)
    outBindings.battleActionGetSinAction          = resolveReq(outBindings.kBattleActionModel, "get_SinAction", 0);
    outBindings.battleActionGetModel              = resolveOpt(outBindings.kBattleActionModel, "get_Model", 0);
    outBindings.battleActionGetSkill              = resolveReq(outBindings.kBattleActionModel, "get_Skill", 0);
    outBindings.battleActionGetMainTargetSinAction = resolveReq(outBindings.kBattleActionModel, "GetMainTargetSinAction", 0);

    // SinActionModel read-only getters (verified #36/#41)
    outBindings.sinGetCurrentSpeed                = resolveReq(outBindings.kSinActionModel, "GetCurrentSpeed", 0, verified_layout::kDiagRvaSinGetCurrSpeed);
    outBindings.sinGetActionSlot                  = resolveOpt(outBindings.kSinActionModel, "get_actionSlot", 0);
    outBindings.sinGetCurrentBattleAction         = resolveOpt(outBindings.kSinActionModel, "get_CurrentBattleAction", 0);
    outBindings.sinGetActionListTargetingThisSlot = resolveReq(outBindings.kSinActionModel, "GetActionListTargetingThisSlot", 0);
    outBindings.sinGetReplacedSinByDefenseSkill   = resolveOpt(outBindings.kSinActionModel, "GetReplacedSinByDefenseSkill", 0);

    // StageController & Limtochess.LimtoSceneController
    outBindings.stageIsAllowedPlayerAction   = resolveOpt(outBindings.kStageController, "IsAllowedPlayerAction", 1);
    outBindings.stageIsAbnormalityBattle     = resolveOpt(outBindings.kStageController, "IsAbnormalityBattle", 0);
    outBindings.stageGetIsModularStageActive = resolveOpt(outBindings.kStageController, "get_IsModularStageActive", 0);
    outBindings.stageGetPhase                = resolveOpt(outBindings.kStageController, "get_Phase", 0);
    if (outBindings.kLimtoSceneController != nullptr) {
        outBindings.limtoGetIsBattleActive = resolveOpt(outBindings.kLimtoSceneController, "get_IsBattleActive", 0);
    }

    // -------------------------------------------------------------------------
    // Stage 5: Discover SinManager/AutoTargetManager & validate P-key hook targets
    // -------------------------------------------------------------------------
    outBindings.sinMgrGetAutoSelect = resolveOpt(outBindings.kSinManager, "get_autoSelect", 0);
    outBindings.sinMgrGetSortingSinActionList = resolveOpt(outBindings.kSinManager, "get_SortingSinActionList", 0);
    outBindings.sinMgrGetInstancesInOrder = resolveOpt(
        outBindings.kSinManager, "GetInstancesInOrder", 0, verified_layout::kDiagRvaSinMgrGetOrders);
    outBindings.sinMgrUpdateAllPlayerTargets = resolveOpt(
        outBindings.kSinManager, "UpdateAllPlayerTargets", 1, verified_layout::kDiagRvaSinMgrUpdTarget);

    // BattleUI Operation slot sync methods
    outBindings.battleUIRootGetNewOpCtrl = resolveOpt(
        outBindings.kBattleUIRoot, "get_NewOperationController", 0, verified_layout::kDiagRvaUiRootGetNewOp);
    outBindings.newOpCtrlGetSinActionSlot = resolveOpt(
        outBindings.kNewOperationController, "GetSinActionSlot", 1, verified_layout::kDiagRvaNewOpGetSlot);
    outBindings.newOpSinActionSlotSetData = resolveOpt(
        outBindings.kNewOperationSinActionSlot, "SetData", 3, verified_layout::kDiagRvaSlotSetData);
    outBindings.newOpSinSlotRevealDefEffect = resolveOpt(
        outBindings.kNewOperationSinSlot, "RevelEquipedDefEffect", 0, verified_layout::kDiagRvaSinSlotReveal);

    {
        std::vector<std::string> uiProblems;
        if (outBindings.kBattleUIRoot == nullptr) uiProblems.push_back("BattleUIRoot class missing");
        if (!outBindings.newOpCtrlGetSinActionSlot.IsValid()) uiProblems.push_back("NewOperationController.GetSinActionSlot(1) missing");
        if (!outBindings.newOpSinActionSlotSetData.IsValid()) uiProblems.push_back("NewOperationSinActionSlot.SetData(3) missing");
        if (!outBindings.bomGetView.IsValid()) uiProblems.push_back("BattleObjectManager.GetView(1) missing");
        outBindings.uiSyncAvailable = uiProblems.empty();
        if (!outBindings.uiSyncAvailable) {
            std::string reason = "uiSync degraded: ";
            for (size_t i = 0; i < uiProblems.size(); ++i) {
                if (i > 0) reason += "; ";
                reason += uiProblems[i];
            }
            outBindings.uiSyncDisabledReason = reason;
            LogWarn("selfcheck", reason);
        }
    }

    outBindings.kAutoTargetManager = DiscoverAutoTargetManagerClass(
        runtime,
        outBindings.kSinManager,
        outBindings.sinMgrGetAutoSelect,
        outBindings.autoSelectByWinRate,
        outBindings.autoSelectByMaxDmg);

    if (!outBindings.autoSelectByWinRate.IsValid()) {
        outcome.missingRequired.push_back("AutoTargetManager.SelectByWinRate");
    } else {
        LogDiagnosticRvaCrossCheck("AutoTargetManager.SelectByWinRate",
                                   outBindings.autoSelectByWinRate,
                                   verified_layout::kDiagRvaSelectByWinRate);
    }

    if (!outBindings.autoSelectByMaxDmg.IsValid()) {
        outcome.missingRequired.push_back("AutoTargetManager.SelectByMaxDmg");
    } else {
        LogDiagnosticRvaCrossCheck("AutoTargetManager.SelectByMaxDmg",
                                   outBindings.autoSelectByMaxDmg,
                                   verified_layout::kDiagRvaSelectByMaxDmg);
    }

    if (outBindings.kAutoTargetManager != nullptr) {
        LogInfo("selfcheck",
                "P-key owner class=" + runtime.ClassNameOf(outBindings.kAutoTargetManager) +
                    " SelectByWinRate rva=" + HexRva(outBindings.autoSelectByWinRate.rva) +
                    " (2026-11-26 ref " + HexRva(verified_layout::kDiagRvaSelectByWinRate) + ")" +
                    " SelectByMaxDmg rva=" + HexRva(outBindings.autoSelectByMaxDmg.rva) +
                    " (2026-11-26 ref " + HexRva(verified_layout::kDiagRvaSelectByMaxDmg) + ")");
    }

    // -------------------------------------------------------------------------
    // Stage 4b: Pinned Write Path (apply.cpp). Verified signatures from #36/#41:
    //   SinActionModel_Player.DeSelectSin()=0, SelectSin(UnitSinModel)=1,
    //   SinActionModel.SelectSin(UnitSinModel, SinActionModel)=2,
    //   SinActionModel_Player.EquipDefenseSin()=0 (MUST NOT be base no-op!),
    //   SinActionModel_Player.UnEquipDefenseSin(bool,bool)=2,
    //   SinActionModel_Player.IsAlreadyEquipedDefense()=0,
    //   SinManager.DeselectAllSin(bool)=1, CancelAutoSelect()=0, SelectWithIdxs(2),
    //   AutoTargetManager.Init()=0.
    // -------------------------------------------------------------------------
    std::vector<std::string> writeProblems;
    auto resolveWrite = [&](Il2CppClass* cls, const char* clsLabel, const char* name, int pinnedArgc, bool hierarchy) -> ResolvedMethod {
        const std::string label = std::string(clsLabel) + "." + name;
        if (cls == nullptr) {
            writeProblems.push_back(label + " class missing");
            return ResolvedMethod{};
        }
        ResolvedMethod exact = hierarchy
                                   ? runtime.FindMethodInHierarchy(cls, name, pinnedArgc)
                                   : runtime.FindMethod(cls, name, pinnedArgc);
        if (exact.IsValid()) {
            return exact;
        }
        ResolvedMethod any = hierarchy
                                 ? runtime.FindMethodInHierarchy(cls, name, -1)
                                 : runtime.FindMethod(cls, name, -1);
        if (any.IsValid()) {
            writeProblems.push_back(label + " argc mismatch (want " + std::to_string(pinnedArgc) +
                                    ", got " + std::to_string(any.paramCount) + ")");
        } else {
            writeProblems.push_back(label + " missing");
        }
        return ResolvedMethod{};
    };

    outBindings.sinDeSelectSin             = resolveWrite(outBindings.kSinActionModelPlayer, "SinActionModel_Player", "DeSelectSin", 0, false);
    outBindings.sinSelectSin1              = resolveWrite(outBindings.kSinActionModelPlayer, "SinActionModel_Player", "SelectSin", 1, false);
    outBindings.sinSelectSin2              = resolveWrite(outBindings.kSinActionModelPlayer, "SinActionModel_Player", "SelectSin", 2, true);
    outBindings.sinEquipDefenseSin         = resolveWrite(outBindings.kSinActionModelPlayer, "SinActionModel_Player", "EquipDefenseSin", 0, false);
    outBindings.sinUnEquipDefenseSin       = resolveWrite(outBindings.kSinActionModelPlayer, "SinActionModel_Player", "UnEquipDefenseSin", 2, false);
    outBindings.sinIsAlreadyEquipedDefense = resolveWrite(outBindings.kSinActionModelPlayer, "SinActionModel_Player", "IsAlreadyEquipedDefense", 0, false);
    outBindings.sinMgrDeselectAllSin       = resolveWrite(outBindings.kSinManager, "SinManager", "DeselectAllSin", 1, false);
    outBindings.sinMgrCancelAutoSelect     = resolveWrite(outBindings.kSinManager, "SinManager", "CancelAutoSelect", 0, false);
    outBindings.sinMgrSelectWithIdxs       = resolveWrite(outBindings.kSinManager, "SinManager", "SelectWithIdxs", 2, false);
    outBindings.autoTargetInit             = resolveWrite(outBindings.kAutoTargetManager, "AutoTargetManager", "Init", 0, false);

    // Guard against accidentally resolving base SinActionModel.EquipDefenseSin (`ret 0` no-op).
    if (outBindings.sinEquipDefenseSin.IsValid() && outBindings.kSinActionModel != nullptr) {
        const ResolvedMethod baseEquip = runtime.FindMethod(outBindings.kSinActionModel, "EquipDefenseSin", 0);
        if (baseEquip.IsValid() && baseEquip.methodPointer == outBindings.sinEquipDefenseSin.methodPointer) {
            writeProblems.push_back("SinActionModel_Player.EquipDefenseSin resolved to base no-op");
            outBindings.sinEquipDefenseSin = ResolvedMethod{};
        }
    }

    outBindings.writePathAvailable = writeProblems.empty();
    if (!outBindings.writePathAvailable) {
        std::string reason = "apply disabled: ";
        for (size_t i = 0; i < writeProblems.size(); ++i) {
            if (i > 0) {
                reason += "; ";
            }
            reason += writeProblems[i];
        }
        outBindings.writePathDisabledReason = reason;
        outcome.missingOptional.push_back(reason);
        LogWarn("selfcheck", reason + " (hooks stay installed; every turn goes native)");
    }

    // Validate hook target prologues BEFORE authorizing hook installation.
    bool winHookable = false;
    bool dmgHookable = false;
    if (outBindings.autoSelectByWinRate.IsValid()) {
        std::string reason;
        winHookable = CheckPrologueRelocatable(outBindings.autoSelectByWinRate, reason);
        if (!winHookable) {
            outcome.missingRequired.push_back("hook_prologue:SelectByWinRate(" + reason + ")");
        }
    }
    if (outBindings.autoSelectByMaxDmg.IsValid()) {
        std::string reason;
        dmgHookable = CheckPrologueRelocatable(outBindings.autoSelectByMaxDmg, reason);
        if (!dmgHookable) {
            outcome.missingRequired.push_back("hook_prologue:SelectByMaxDmg(" + reason + ")");
        }
    }

    outcome.methodsOk = outcome.classesOk &&
                        outBindings.unitGetSkillList.IsValid() &&
                        outBindings.unitIsAlly.IsValid() &&
                        outBindings.unitIsOpponent.IsValid() &&
                        outBindings.unitGetBuffList.IsValid() &&
                        outBindings.unitGetActivatedBuffModels.IsValid() &&
                        outBindings.unitIsAliveOnBattleField.IsValid() &&
                        outBindings.skillGetDefenseType.IsValid() &&
                        outBindings.skillGetID.IsValid() &&
                        outBindings.skillGetDefaultPower.IsValid() &&
                        outBindings.skillGetCoinList.IsValid() &&
                        outBindings.unitSinGetSkill.IsValid() &&
                        outBindings.battleActionGetSinAction.IsValid() &&
                        outBindings.battleActionGetSkill.IsValid() &&
                        outBindings.battleActionGetMainTargetSinAction.IsValid() &&
                        outBindings.sinGetCurrentSpeed.IsValid() &&
                        outBindings.sinGetActionListTargetingThisSlot.IsValid();

    outcome.hookTargetsOk = winHookable && dmgHookable &&
                            (outBindings.autoSelectByWinRate.methodPointer !=
                             outBindings.autoSelectByMaxDmg.methodPointer);

    // Fail-closed verdict: ZERO missing required symbols allowed.
    outcome.ok = outcome.il2cppApiOk &&
                 outcome.classesOk &&
                 outcome.methodsOk &&
                 outcome.hookTargetsOk &&
                 outcome.missingRequired.empty();

    outBindings.requiredBindingsValid = outcome.ok;

    std::ostringstream oss;
    if (outcome.ok) {
        oss << "Self-check PASSED: 22/22 IL2CPP APIs, all required classes/methods and AutoTargetManager P-key hooks verified"
            << " (writePath=" << (outBindings.writePathAvailable ? "OK" : "DISABLED")
            << ", uiSync=" << (outBindings.uiSyncAvailable ? "OK" : "DEGRADED")
            << ", optional missing=" << outcome.missingOptional.size() << ")";
        outcome.summary = oss.str();
        LogInfo("selfcheck", outcome.summary);
    } else {
        oss << "Self-check FAILED (fail-closed, ZERO hooks installed): missing "
            << outcome.missingRequired.size() << " required symbol(s): ";
        for (size_t i = 0; i < outcome.missingRequired.size(); ++i) {
            if (i > 0) {
                oss << ", ";
            }
            oss << outcome.missingRequired[i];
        }
        outcome.summary = oss.str();
        LogError("selfcheck", outcome.summary);
    }

    return outcome;
}

}  // namespace smartp
