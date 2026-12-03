// SmartP v2 — Built-in rule registry & RuleMeta table backed by generated/builtin_rules.hpp.
// Pure C++17 STL only (ZERO <windows.h>, ZERO game memory access).

#include "smartp/rule_engine.h"
#include "smartp/toggles.h"
#include "../../generated/builtin_rules.hpp"

#include <cstring>
#include <array>

namespace smartp {

// These rules compare concrete skill/target pairs or several slots together.
// Their shared metadata drives registration, saved switches and the settings menu.
static const RuleMeta tactical[] = {
    {"gen.defense_s3", u8"守备转三技", u8"本槽无可用普通三技且满足转技条件时，使用对应守备", u8"需要状态数据", RuleGroup::General, RuleEffectKind::Force, true},
    {"id.ding_cards", u8"定事务所｜对色组札", u8"最左槽优先使用同色普攻。缺色时按设置选用同色 E.G.O 或反击", u8"需要组札与可用技能", RuleGroup::Identity, RuleEffectKind::Force, true},
    {"id.thumb_overheat", u8"拇指默尔索｜过热反击", u8"过热且基础攻击拼点劣势时，对同一目标使用可拼点反击", u8"需要状态和敌方意图", RuleGroup::Identity, RuleEffectKind::Force, true},
    {"id.thumb_hunt", u8"蜘蛛巢拇指｜狩猎拼点", u8"罗佳与狩猎目标拼点。希斯克利夫对决斗高潮达 5 层的目标使用三技", u8"需要标记与可接拼点", RuleGroup::Identity, RuleEffectKind::Force, true},
    {"id.index_prescript", u8"食指｜指令与解放", u8"根据指令选择技能和目标。李箱与堂吉诃德可分别设置解放优先级", u8"需要指令与技能印记", RuleGroup::Identity, RuleEffectKind::Force, true},
    {"id.defense_setup", u8"守备启动｜装填与姿态", u8"装填或切换姿态时，每人每回合最多使用一个槽", u8"需要弹药或姿态", RuleGroup::Identity, RuleEffectKind::Force, true},
    {"team.rupture_count", u8"破裂｜保层", u8"按命中顺序预测破裂层数。预计归零时，按策略换技或守备", u8"需要目标破裂层数", RuleGroup::Team, RuleEffectKind::Force, true},
    {"team.sinking_count", u8"沉沦｜保层", u8"按命中顺序预测沉沦层数。预计归零时，按策略换技或守备", u8"需要目标沉沦层数", RuleGroup::Team, RuleEffectKind::Force, true}
};
constexpr size_t totalRules = generated::kBuiltinRuleCount + std::size(tactical);
static_assert(totalRules <= kMaxRules, "Too many SmartP rules");

const RuleMeta* GetBuiltinRuleMetas(size_t& outCount) noexcept {
    static const auto table = [] {
        std::array<RuleMeta, totalRules> result{};
        auto end = std::copy(std::begin(generated::kBuiltinRuleMetas), std::end(generated::kBuiltinRuleMetas), result.begin());
        std::copy(std::begin(tactical), std::end(tactical), end);
        return result;
    }();
    outCount = table.size();
    return table.data();
}

size_t GetBuiltinRuleCount() noexcept {
    return totalRules;
}

const RuleMeta* GetBuiltinRuleMeta(size_t idx) noexcept {
    size_t count;
    auto table = GetBuiltinRuleMetas(count);
    return idx < count ? table + idx : nullptr;
}

int FindBuiltinRuleIndex(const char* id) noexcept {
    if (!id || id[0] == '\0') return -1;
    size_t count;
    auto table = GetBuiltinRuleMetas(count);
    for (size_t i = 0; i < count; ++i) {
        if (std::strcmp(table[i].id, id) == 0) {
            return static_cast<int>(i);
        }
    }
    return -1;
}

const std::vector<RuleSpec>& RuleRegistry::BuiltinRules() {
    static const auto kRules = [] {
        auto result = generated::BuildBuiltinRuleSpecs();
        for (const auto& meta : tactical) {
            RuleSpec r;
            r.id = meta.id;
            r.displayNameUtf8 = meta.displayNameUtf8;
            r.summaryUtf8 = meta.summaryUtf8;
            r.dependencyUtf8 = meta.dependencyUtf8;
            r.group = meta.group;
            r.effectKind = meta.effectKind;
            r.defaultEnabled = meta.defaultEnabled;
            r.dependencyTag = "buff";
            result.push_back(std::move(r));
        }
        return result;
    }();
    return kRules;
}

const RuleSpec* RuleRegistry::FindById(const std::string& id) {
    const auto& rules = BuiltinRules();
    for (const auto& r : rules) {
        if (r.id == id) return &r;
    }
    return nullptr;
}

size_t RuleRegistry::Count() noexcept {
    return totalRules;
}

} // namespace smartp
