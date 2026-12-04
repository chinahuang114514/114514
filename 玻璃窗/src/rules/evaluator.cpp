// SmartP v2 — Pure C++17 rule pass compilation, dependency degradation & arbitration.
// ZERO <windows.h>, ZERO game memory access.

#include "smartp/rule_engine.h"

#include <algorithm>

namespace smartp {

namespace {

bool SlotHasSkillWithTag(const SlotView& slot, const std::string& tag) noexcept {
    if (tag.empty()) return false;
    for (const auto& sk : slot.availableSkills) {
        if (sk.HasTag(tag)) return true;
    }
    return false;
}

bool UnitHasAnyBuffAtLeast(const UnitView* unit,
                           const std::vector<std::string>& keywords,
                           int threshold) noexcept {
    if (!unit) return false;
    for (const auto& kw : keywords) {
        const BuffView* b = unit->FindBuff(kw);
        if (!b) continue;
        const int val = (threshold <= 1)
                            ? std::max(std::max(b->stack, b->potency), b->turn)
                            : std::max(b->stack, b->potency);
        if (val >= threshold) return true;
    }
    return false;
}

bool CheckRuleDependency(const RuleSpec& rule,
                         const Snapshot& snap,
                         const char*& outReasonUtf8) noexcept {
    outReasonUtf8 = nullptr;
    if (rule.dependencyTag.empty()) return true;

    if (rule.dependencyTag == "threat_focused") {
        if (!snap.hasThreatData) {
            outReasonUtf8 = u8"缺少敌方意图数据";
            return false;
        }
        if (snap.encounterType == EncounterType::Normal) {
            outReasonUtf8 = u8"仅限集中战";
            return false;
        }
        return true;
    }
    if (rule.dependencyTag == "buff") {
        if (!snap.hasBuffData) {
            outReasonUtf8 = u8"缺少战斗状态数据";
            return false;
        }
        return true;
    }
    if (rule.dependencyTag == "death_prevent") {
        if (!snap.hasBuffData) {
            outReasonUtf8 = u8"缺少战斗状态数据";
            return false;
        }
        if (!snap.hasDeathPreventData) {
            outReasonUtf8 = u8"缺少免死状态标记";
            return false;
        }
        return true;
    }
    if (rule.dependencyTag == "awaken") {
        if (!snap.hasAwakenData) {
            outReasonUtf8 = u8"缺少同步觉醒数据";
            return false;
        }
        return true;
    }
    return true;
}

} // namespace

bool SlotBanSet::IsDefenseBanned(DefenseType defType) const noexcept {
    if (defType == DefenseType::Attack) return false;
    if (forbidAllDefense) return true;
    for (DefenseType dt : bannedDefenseTypes) {
        if (dt == defType) return true;
    }
    return false;
}

bool SlotBanSet::IsAllDefenseBanned() const noexcept {
    if (forbidAllDefense) return true;
    return IsDefenseBanned(DefenseType::Guard) &&
           IsDefenseBanned(DefenseType::Evade) &&
           IsDefenseBanned(DefenseType::Counter);
}

bool SlotBanSet::IsSkillBanned(const SkillView& skill,
                               const SlotView& slot,
                               const UnitView* targetUnit) const {
    if (skill.IsDefense()) {
        return IsDefenseBanned(skill.defType);
    }

    for (const auto& tag : bannedSkillTags) {
        if (skill.HasTag(tag)) return true;
    }
    for (int tier : bannedSkillTiers) {
        if (skill.tier == tier) return true;
    }

    for (const auto& tb : targetBuffBans) {
        bool matchesSkill = false;
        if (!tb.skillTag.empty() && SlotHasSkillWithTag(slot, tb.skillTag)) {
            matchesSkill = skill.HasTag(tb.skillTag);
        } else if (tb.skillTag != "TremorBurst" && tb.fallbackTier > 0) {
            matchesSkill = (skill.tier == tb.fallbackTier);
        }
        if (!matchesSkill) continue;

        if (targetUnit != nullptr) {
            if (!UnitHasAnyBuffAtLeast(targetUnit, tb.requiredBuffs, tb.minThreshold)) {
                return true;
            }
        } else if (tb.bannedAgainstAllEnemies) {
            return true;
        }
    }

    return false;
}

SlotBanSet CompiledRulePass::ComputeBanSet(const Snapshot& snap,
                                           const SlotView& slot,
                                           const UnitView* unit) const {
    SlotBanSet ban;
    for (const RuleSpec* rule : activeForbidRules) {
        if (!rule) continue;
        if (!EvaluateAllPredicates(*rule, snap, slot, unit, effectiveThreatIndex)) {
            continue;
        }

        const ActionSpec& a = rule->action;
        bool added = false;

        if (a.kind == RuleActionKind::ForbidDefense) {
            if (!a.filterDefType) {
                ban.forbidAllDefense = true;
            } else {
                ban.bannedDefenseTypes.push_back(a.targetDefType);
            }
            added = true;
        } else if (a.kind == RuleActionKind::ForbidSkillTier) {
            if (!a.targetBuffKeywords.empty()) {
                TargetBuffBan tb;
                tb.skillTag = a.skillTag;
                tb.fallbackTier = a.skillTier;
                tb.requiredBuffs = a.targetBuffKeywords;
                tb.minThreshold = std::max(1, a.targetBuffThreshold);
                tb.ruleId = rule->id;

                bool anyEnemySatisfies = false;
                for (const auto& eu : snap.units) {
                    if (eu.isAlly || !eu.alive) continue;
                    if (UnitHasAnyBuffAtLeast(&eu, tb.requiredBuffs, tb.minThreshold)) {
                        anyEnemySatisfies = true;
                        break;
                    }
                }
                tb.bannedAgainstAllEnemies = !anyEnemySatisfies;
                ban.targetBuffBans.push_back(std::move(tb));
                added = true;
            } else {
                if (!a.skillTag.empty() && SlotHasSkillWithTag(slot, a.skillTag)) {
                    ban.bannedSkillTags.push_back(a.skillTag);
                } else if (a.skillTier > 0) {
                    ban.bannedSkillTiers.push_back(a.skillTier);
                }
                added = true;
            }
        }

        if (added) {
            ban.appliedRuleIds.push_back(rule->id);
        }
    }
    return ban;
}

std::vector<ForceMatch> CompiledRulePass::MatchForceRules(const Snapshot& snap,
                                                          const SlotView& slot,
                                                          const UnitView* unit) const {
    std::vector<ForceMatch> matches;
    for (const RuleSpec* rule : activeForceRules) {
        if (!rule) continue;
        if (!EvaluateAllPredicates(*rule, snap, slot, unit, effectiveThreatIndex)) {
            continue;
        }
        ForceMatch fm;
        fm.rule = rule;
        fm.ruleId = rule->id;
        fm.action = rule->action;
        fm.specificity = rule->specificity;
        fm.priority = rule->priority;
        matches.push_back(std::move(fm));
    }
    return matches;
}

EffectiveParams CompiledRulePass::ComputeEffectiveParams(const Snapshot& snap,
                                                         const SlotView& slot,
                                                         const UnitView* unit) const {
    EffectiveParams p;
    for (const RuleSpec* rule : activeParamRules) {
        if (!rule) continue;
        if (!EvaluateAllPredicates(*rule, snap, slot, unit, effectiveThreatIndex)) {
            continue;
        }
        const ParamOverrideSpec& ov = rule->action.params;
        if (ov.hasThetaWin) p.thetaWin = ov.thetaWin;
        if (ov.hasThetaAmb) p.thetaAmb = ov.thetaAmb;
        if (ov.hasThetaHopeless) p.thetaHopeless = ov.thetaHopeless;
        if (ov.hasBailoutWinRate) p.bailoutWinRate = ov.bailoutWinRate;
        if (ov.hasCostLambda) p.costLambda = ov.costLambda;
        if (ov.hasStealRho) p.stealRho = ov.stealRho;
        if (ov.allowRelaxedGuardBailout) p.relaxedGuardBailout = true;
        p.appliedParamRules.push_back(rule->id);
    }
    return p;
}

CompiledRulePass PrepareRulePass(const Snapshot& snap,
                                 const ToggleState& toggles,
                                 ToggleState* outDegraded) {
    CompiledRulePass pass;
    if (outDegraded) {
        *outDegraded = toggles;
        outDegraded->ClearDegraded();
    }

    if (snap.hasThreatData) {
        pass.effectiveThreatIndex = snap.BuildEffectiveThreatIndex();
    }

    if (!toggles.masterEnabled) {
        return pass;
    }

    const auto& rules = RuleRegistry::BuiltinRules();
    const size_t n = std::min(rules.size(), std::min(toggles.ruleCount, kMaxRules));

    for (size_t i = 0; i < n; ++i) {
        if (!toggles.enabled[i]) continue;
        const RuleSpec& rule = rules[i];

        const char* degradeReason = nullptr;
        if (!CheckRuleDependency(rule, snap, degradeReason)) {
            if (outDegraded) {
                outDegraded->SetDegraded(i, true, degradeReason);
            }
            continue;
        }

        if (rule.effectKind == RuleEffectKind::Branch) {
            if (rule.id == "core.clash_first") pass.coreClashFirst = true;
            else if (rule.id == "core.steal") pass.coreSteal = true;
            else if (rule.id == "core.guard_gate") pass.coreGuardGate = true;
        } else if (rule.effectKind == RuleEffectKind::Force) {
            if (rule.action.kind != RuleActionKind::None) pass.activeForceRules.push_back(&rule);
        } else if (rule.effectKind == RuleEffectKind::Forbid) {
            pass.activeForbidRules.push_back(&rule);
        } else if (rule.effectKind == RuleEffectKind::Param) {
            pass.activeParamRules.push_back(&rule);
        }
    }

    // Deterministic FORCE order: specificity desc -> priority desc -> id asc.
    std::sort(pass.activeForceRules.begin(), pass.activeForceRules.end(),
              [](const RuleSpec* a, const RuleSpec* b) {
                  if (a->specificity != b->specificity) return a->specificity > b->specificity;
                  if (a->priority != b->priority) return a->priority > b->priority;
                  return a->id < b->id;
              });

    // PARAM order: lower specificity applied first so higher specificity wins.
    std::sort(pass.activeParamRules.begin(), pass.activeParamRules.end(),
              [](const RuleSpec* a, const RuleSpec* b) {
                  if (a->specificity != b->specificity) return a->specificity < b->specificity;
                  if (a->priority != b->priority) return a->priority < b->priority;
                  return a->id < b->id;
              });

    return pass;
}

} // namespace smartp
