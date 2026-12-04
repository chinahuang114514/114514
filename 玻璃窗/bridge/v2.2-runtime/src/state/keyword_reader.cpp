#include "smartp/keyword_reader.h"

#include "smartp/bootstrap.h"
#include "smartp/il2cpp_runtime.h"
#include "smartp/log.h"
#include "smartp/safe_call.h"
#include "smartp/snapshot.h"
#include "smartp/state_reader.h"

#include <cstring>
#include <mutex>
#include <string>
#include <vector>

namespace smartp {
namespace {

// 策略层认这两个 tag；这里补的是技能侧那一个。
constexpr const char* kPrescriptKeyword = "IndexPrescriptTargetMarkToEnemy";
constexpr const char* kPrescriptTag = "IndexPrescriptTargetMarkToEnemy";

// Resolve one enum member's numeric value, or -1 when unavailable.
int32_t ResolveEnumValue(Il2CppRuntime& runtime, const char* enumName, const char* memberName) {
    const auto& api = runtime.Api();
    Il2CppClass* enumClass = runtime.FindClassAnyImage("", enumName);
    if (enumClass == nullptr) {
        return -1;
    }
    if (api.runtime_class_init != nullptr) {
        SafeCallVoid1(reinterpret_cast<uintptr_t>(api.runtime_class_init), enumClass);
    }
    for (const auto& field : runtime.EnumerateFields(enumClass)) {
        if (!field.IsValid() || !field.IsStatic() || field.name != memberName) {
            continue;
        }
        int32_t resolved = 0;
        if (runtime.ReadStaticFieldValue(enumClass, field.fieldInfo, &resolved)) {
            return resolved;
        }
    }
    return -1;
}

struct KeywordBinding {
    const MethodInfo* method = nullptr;
    uintptr_t pointer = 0;
    int32_t prescriptValues[4] = {-1, -1, -1, -1};
    int prescriptCount = 0;
    int32_t sinkingSurgeValue = -1;
    int32_t vibrationExplosionValue = -1;
    bool ready = false;

    void AddPrescript(int32_t value) {
        if (value < 0 || prescriptCount >= 4) {
            return;
        }
        for (int i = 0; i < prescriptCount; ++i) {
            if (prescriptValues[i] == value) {
                return;
            }
        }
        prescriptValues[prescriptCount++] = value;
    }
};

KeywordBinding& Binding() {
    static KeywordBinding binding;
    static std::once_flag once;
    std::call_once(once, []() {
        Il2CppRuntime& runtime = GetGlobalIl2CppRuntime();
        const auto& api = runtime.Api();
        const GameBindings& bindings = GetGlobalBindings();
        if (bindings.kSkillModel == nullptr || api.class_get_method_from_name == nullptr) {
            return;
        }
        const MethodInfo* method = api.class_get_method_from_name(bindings.kSkillModel, "HasKeyword", 1);
        if (method == nullptr) {
            LogWarn("keyword", "SkillModel.HasKeyword 未解析到，技能关键字标记不可用");
            return;
        }
        const uintptr_t pointer = runtime.ExtractMethodPointer(method);
        if (pointer == 0) {
            LogWarn("keyword", "SkillModel.HasKeyword 指针无效，技能关键字标记不可用");
            return;
        }
        // The same member name exists in two enums with different numbering
        // (SKILL_KEYWORD 1306 vs BUFF_UNIQUE_KEYWORD 1317 on the 2026-12 build).
        // Query both so a numbering change cannot silently disable the mark.
        binding.AddPrescript(ResolveEnumValue(runtime, "SKILL_KEYWORD", kPrescriptKeyword));
        binding.AddPrescript(ResolveEnumValue(runtime, "BUFF_UNIQUE_KEYWORD", kPrescriptKeyword));
        binding.sinkingSurgeValue = ResolveEnumValue(runtime, "SKILL_KEYWORD", "SinkingSurge");
        binding.vibrationExplosionValue = ResolveEnumValue(runtime, "SKILL_KEYWORD", "VibrationExplosion");
        binding.method = method;
        binding.pointer = pointer;
        binding.ready = (binding.prescriptCount > 0 ||
                         binding.sinkingSurgeValue >= 0 ||
                         binding.vibrationExplosionValue >= 0);
        for (int i = 0; i < binding.prescriptCount; ++i) {
            LogInfo("keyword", std::string("技能印记候选值: ") + kPrescriptKeyword + "=" +
                                   std::to_string(binding.prescriptValues[i]));
        }
        if (binding.sinkingSurgeValue >= 0) {
            LogInfo("keyword", "技能关键字: SinkingSurge=" + std::to_string(binding.sinkingSurgeValue));
        }
        if (binding.vibrationExplosionValue >= 0) {
            LogInfo("keyword", "技能关键字: VibrationExplosion=" + std::to_string(binding.vibrationExplosionValue));
        }
    });
    return binding;
}


}  // namespace

namespace {

struct MarkedActionBinding {
    const MethodInfo* method = nullptr;
    uintptr_t pointer = 0;
    bool ready = false;
};

MarkedActionBinding& GetMarkedActionBinding() {
    static MarkedActionBinding binding;
    static std::once_flag once;
    std::call_once(once, []() {
        Il2CppRuntime& runtime = GetGlobalIl2CppRuntime();
        const auto& api = runtime.Api();
        if (api.class_get_method_from_name == nullptr) {
            return;
        }
        Il2CppClass* utilClass = runtime.FindClassAnyImage("", "IndexUtility");
        if (utilClass == nullptr) {
            return;
        }
        const MethodInfo* method = api.class_get_method_from_name(utilClass, "IsMarkedAction", 1);
        if (method == nullptr) {
            return;
        }
        const uintptr_t pointer = runtime.ExtractMethodPointer(method);
        if (pointer == 0) {
            return;
        }
        binding.method = method;
        binding.pointer = pointer;
        binding.ready = true;
    });
    return binding;
}

// 真正的运行时指令印记挂在 UnitSinModel._currentAction._systemAbilityDetail._activatedAbilityList 里，
// 类名为 BAS_IndexFingerMissionAction（IndexUtility.IsMarkedAction 查的正是这一项）。
// 之前的 HasIndexMarkAbility 查的是 SkillModel 静态能力列表，会把食指全部基础技能都误标，已移除。
bool IsUnitSinPrescriptMarked(void* unitSinModel) noexcept {
    if (unitSinModel == nullptr ||
        !IsReadablePtr(unitSinModel, verified_layout::kUnitSinCurrentActionOff + sizeof(void*))) {
        return false;
    }

    void* battleAction = nullptr;
    if (!SafeReadPtrAt(unitSinModel, verified_layout::kUnitSinCurrentActionOff, battleAction) ||
        battleAction == nullptr) {
        return false;
    }

    // 主路径：纯只读内存遍历 _systemAbilityDetail(+0x68)->_activatedAbilityList(+0x10)，零 GC 分配。
    void* sysDetail = nullptr;
    void* listObj = nullptr;
    if (IsReadablePtr(battleAction, verified_layout::kBattleActionSysAbilityOff + sizeof(void*)) &&
        SafeReadPtrAt(battleAction, verified_layout::kBattleActionSysAbilityOff, sysDetail) &&
        sysDetail != nullptr &&
        IsReadablePtr(sysDetail, verified_layout::kSysAbilityActivatedListOff + sizeof(void*)) &&
        SafeReadPtrAt(sysDetail, verified_layout::kSysAbilityActivatedListOff, listObj) &&
        listObj != nullptr) {
        std::vector<void*> abilities;
        if (SafeReadIl2CppListRefs(listObj, abilities, 32)) {
            Il2CppRuntime& runtime = GetGlobalIl2CppRuntime();
            const auto& api = runtime.Api();
            if (api.object_get_class != nullptr && api.class_get_name != nullptr) {
                for (void* ability : abilities) {
                    if (ability == nullptr ||
                        !IsReadablePtr(ability, verified_layout::kSysAbilityDestroyedOff + 1)) {
                        continue;
                    }
                    uint8_t destroyed = 0;
                    if (SafeReadAt<uint8_t>(ability, verified_layout::kSysAbilityDestroyedOff, destroyed) &&
                        destroyed != 0) {
                        continue;
                    }
                    Il2CppClass* klass = api.object_get_class(reinterpret_cast<Il2CppObject*>(ability));
                    const char* name = (klass != nullptr) ? api.class_get_name(klass) : nullptr;
                    if (name != nullptr && std::strcmp(name, "BAS_IndexFingerMissionAction") == 0) {
                        return true;
                    }
                }
                return false;
            }
        }
    }

    // 兜底路径：仅当对象布局在游戏更新后漂移、主路径读不到列表时，回退到 IndexUtility.IsMarkedAction。
    MarkedActionBinding& fallback = GetMarkedActionBinding();
    if (fallback.ready) {
        bool marked = false;
        if (SafeCall2<bool>(fallback.pointer, battleAction, fallback.method, marked)) {
            return marked;
        }
    }
    return false;
}

void AddTagUnique(SkillView& skill, const char* tagName) {
    for (const auto& tag : skill.tags) {
        if (tag == tagName) {
            return;
        }
    }
    skill.tags.push_back(tagName);
}

}  // namespace

void ApplyUnitSinMarkTags(SkillView& skill, void* unitSinModel) noexcept {
    if (!IsUnitSinPrescriptMarked(unitSinModel)) {
        return;
    }
    AddTagUnique(skill, "PrescriptMarked");
    static std::once_flag firstMark;
    std::call_once(firstMark, [&skill]() {
        LogInfo("keyword", "首个运行时指令印记命中(BAS_IndexFingerMissionAction) id=" +
                               std::to_string(skill.id) + " index=" + std::to_string(skill.slotIndex));
    });
}

void ApplySkillKeywordTags(SkillView& skill, void* skillModel) noexcept {
    if (skillModel == nullptr) {
        return;
    }

    // 花箱三技能（1010403）固定带沉沦泛滥，防止 HasKeyword 漏报导致保层或禁用误判。
    if (skill.id == 1010403) {
        AddTagUnique(skill, "SinkingDeluge");
    }

    KeywordBinding& binding = Binding();
    if (!binding.ready) {
        return;
    }

    // 1. 技能关键字 1306/1317（游戏后续若改用关键字标记指令，这里仍然生效）。
    bool present = false;
    for (int i = 0; i < binding.prescriptCount && !present; ++i) {
        bool hit = false;
        if (SafeCall3<bool>(binding.pointer, skillModel, binding.prescriptValues[i], binding.method, hit) && hit) {
            present = true;
            static std::once_flag firstKeywordHit;
            std::call_once(firstKeywordHit, [&skill, i]() {
                LogInfo("keyword", "首个关键字命中的技能 id=" + std::to_string(skill.id) +
                                       " 值=" + std::to_string((int)i));
            });
        }
    }
    if (present) {
        AddTagUnique(skill, kPrescriptTag);
    }

    // 2. 沉沦泛滥 (SinkingSurge -> SinkingDeluge)
    if (binding.sinkingSurgeValue >= 0) {
        bool hit = false;
        if (SafeCall3<bool>(binding.pointer, skillModel, binding.sinkingSurgeValue, binding.method, hit) && hit) {
            AddTagUnique(skill, "SinkingDeluge");
        }
    }

    // 3. 震颤引爆 (VibrationExplosion -> TremorBurst)
    if (binding.vibrationExplosionValue >= 0) {
        bool hit = false;
        if (SafeCall3<bool>(binding.pointer, skillModel, binding.vibrationExplosionValue, binding.method, hit) && hit) {
            AddTagUnique(skill, "TremorBurst");
        }
    }
}

}  // namespace smartp