#include "tactical_planner.h"
#include "smartp/clash_dp.h"

#include <algorithm>
#include <cmath>
#include <numeric>
#include <set>

namespace smartp {
namespace {

bool enabled(const ToggleState& state, const char* id) {
    return state.IsEnabled(id);
}

bool has(const UnitView& u, const std::string& id) {
    return u.FindBuff(id) || u.HasKeyword(id);
}

bool contains(const std::vector<int>& ids, int id) {
    return std::find(ids.begin(), ids.end(), id) != ids.end();
}

// Index 人格身上带着当前回合的指令阶段（IndexPrescriptYi_0..3 等）。
bool hasPrescriptStage(const UnitView& u) {
    static const char* kPrefixes[] = {"IndexPrescriptYi_", "IndexPrescriptDon_", "IndexPrescriptFaust_"};
    for (const char* prefix : kPrefixes)
        for (int i = 0; i < 4; ++i)
            if (has(u, std::string(prefix) + std::to_string(i))) return true;
    return false;
}

bool sameOwner(const SlotView& a, const SlotView& b) {
    return a.ownerInstanceId && b.ownerInstanceId ? a.ownerInstanceId == b.ownerInstanceId
        : a.ownerPersonalityId != 0 && a.ownerPersonalityId == b.ownerPersonalityId;
}

bool hasS3(const SlotView& s) {
    for (const auto& k : s.availableSkills)
        if (k.usable && k.IsAttack() && !k.IsEgo() && k.tier == 3) return true;
    return false;
}

bool hasDefense(const SlotView& s, int id) {
    for (const auto& k : s.availableSkills)
        if (k.usable && k.IsDefense() && k.id == id) return true;
    return false;
}

struct Option {
    int index, target;
    bool clash;
    double win, damage;
};

struct Choices {
    const Snapshot& snap;
    const SlotView& slot;
    const UnitView& unit;
    const CompiledRulePass& pass;
    const TurnPlan& plan;
    std::vector<Option> options;

    Choices(const Snapshot& s, const SlotView& sl, const UnitView& u,
            const CompiledRulePass& p, const TurnPlan& pl)
        : snap(s), slot(sl), unit(u), pass(p), plan(pl) {
        const auto ban = pass.ComputeBanSet(s, sl, &u);
        const bool prescriptUnit = hasPrescriptStage(u);
        for (int i = 0; i < int(sl.availableSkills.size()); ++i) {
            const auto& k = sl.availableSkills[i];
            if (!k.usable || (k.IsDefense() && ban.IsDefenseBanned(k.defType))) continue;
            if (k.IsDefense() && !ban.IsSkillBanned(k, sl, nullptr))
                options.push_back({i, -1, false, 0, 0});
            for (const auto& e : s.enemySlots) {
                const auto* foe = s.FindUnitForSlot(e);
                if ((foe && !foe->alive) || ban.IsSkillBanned(k, sl, foe)) continue;
                // 指令标对象即使没有指向本槽位也可以主动打过去，否则指令永远只能在“对方正好打你”时成立。
                const bool prescriptFoe = prescriptUnit && foe && has(*foe, "IndexPrescriptTargetToEnemy");
                const auto* enemySkill = e.GetEnemyPlannedSkill();
                auto it = p.effectiveThreatIndex.find(e.slotId);
                bool incoming = it != p.effectiveThreatIndex.end() && contains(it->second, sl.slotId);
                bool targeted = contains(sl.currentTargetSlotIds, e.slotId);
                if (k.targetFixed && !targeted) continue;
                if (!prescriptFoe && s.encounterType != EncounterType::AbnormalityFocused && !targeted && !incoming &&
                    !(s.enemySlots.size() == 1 && sl.currentTargetSlotIds.empty())) continue;
                bool redirect = s.encounterType == EncounterType::AbnormalityFocused && sl.speed > e.speed &&
                                enemySkill && !enemySkill->targetFixed;
                bool clash = k.canDuel && enemySkill && enemySkill->canDuel &&
                             (enemySkill->IsAttack() || enemySkill->defType == DefenseType::Counter) &&
                             it != p.effectiveThreatIndex.end() && !it->second.empty() && (incoming || redirect);
                if (k.IsDefense() && !incoming && !clash) continue;
                const double win = clash ? EstimateClashWinRate(k, *enemySkill, &u, foe) : 0;
                const double damage = EstimateSkillDamageProxy(k, u.sp,
                    u.offenseLevel + k.skillLevelCorrection - (foe ? foe->defenseLevel : 0));
                options.push_back({i, e.slotId, clash, win, damage});
            }
        }
    }

    const SkillView& skill(const Option& o) const { return slot.availableSkills[o.index]; }

    const UnitView* foe(const Option& o) const {
        const auto* e = snap.FindEnemySlot(o.target);
        return e ? snap.FindUnitForSlot(*e) : nullptr;
    }

    bool coveredElsewhere(int target) const {
        for (const auto& a : plan.actions) {
            if (a.mySlotId == slot.slotId || a.targetEnemySlotId != target) continue;
            const auto* other = snap.FindMySlot(a.mySlotId);
            const auto* e = snap.FindEnemySlot(target);
            if (!other || !e || a.chosenSkillIndex < 0 || size_t(a.chosenSkillIndex) >= other->availableSkills.size()) continue;
            const auto& k = other->availableSkills[a.chosenSkillIndex];
            const auto* es = e->GetEnemyPlannedSkill();
            auto it = pass.effectiveThreatIndex.find(target);
            if (k.canDuel && es && es->canDuel && it != pass.effectiveThreatIndex.end() &&
                (contains(it->second, a.mySlotId) || (!es->targetFixed && other->speed > e->speed &&
                  snap.encounterType == EncounterType::AbnormalityFocused)) &&
                (a.kind == ActionKind::Clash || a.kind == ActionKind::RuleForce)) return true;
        }
        return false;
    }

    bool isIncoming(int target) const {
        auto it = pass.effectiveThreatIndex.find(target);
        return it != pass.effectiveThreatIndex.end() && contains(it->second, slot.slotId);
    }

    // 速度更快的 Native 队友（尚未被策略覆写）大概率会由原版自动接走瞄准自己的敌槽，
    // 慢速食指槽若抢指该敌槽会被原版更快队友顶掉拼点、变成单方面攻击。
    bool likelyClashedByFasterNativeAlly(int target) const {
        if (snap.encounterType != EncounterType::AbnormalityFocused) return false;
        auto it = pass.effectiveThreatIndex.find(target);
        if (it == pass.effectiveThreatIndex.end()) return false;
        for (int allySlotId : it->second) {
            if (allySlotId == slot.slotId) continue;
            const auto* other = snap.FindMySlot(allySlotId);
            if (!other || other->speed <= slot.speed) continue;
            const auto* a = plan.FindActionForSlot(allySlotId);
            if (!a || a->kind == ActionKind::Native) return true;
        }
        return false;
    }

    // 若已有速度不低于本槽（且更早提交）的己方槽接走了该敌槽拼点，本槽再指过去就是单方面攻击（必中）。
    bool oneSidedBehindClash(int target) const {
        for (const auto& a : plan.actions) {
            if (a.mySlotId == slot.slotId || a.targetEnemySlotId != target) continue;
            const auto* other = snap.FindMySlot(a.mySlotId);
            const auto* e = snap.FindEnemySlot(target);
            if (!other || !e || a.chosenSkillIndex < 0 || size_t(a.chosenSkillIndex) >= other->availableSkills.size()) continue;
            const auto& k = other->availableSkills[a.chosenSkillIndex];
            const auto* es = e->GetEnemyPlannedSkill();
            auto it = pass.effectiveThreatIndex.find(target);
            if (k.canDuel && es && es->canDuel && it != pass.effectiveThreatIndex.end() &&
                (contains(it->second, a.mySlotId) || (!es->targetFixed && other->speed > e->speed &&
                  snap.encounterType == EncounterType::AbnormalityFocused)) &&
                (a.kind == ActionKind::Clash || a.kind == ActionKind::RuleForce) &&
                (other->speed > slot.speed || (other->speed == slot.speed && other->slotId < slot.slotId))) {
                return true;
            }
        }
        return false;
    }

    const Option* current(const PlannedSlotAction& a) const {
        for (const auto& o : options)
            if (o.index == a.chosenSkillIndex && o.target == a.targetEnemySlotId) return &o;
        return nullptr;
    }

    template<class Score> const Option* best(Score score) const {
        const Option* pick = nullptr;
        double high = -1e30;
        for (const auto& o : options) {
            const double value = score(o);
            if (std::isfinite(value) && value > high) { pick = &o; high = value; }
        }
        return pick;
    }

    double value(const Option& o) const {
        return (o.clash && !coveredElsewhere(o.target) ? 10.0 * o.win : 0) +
               o.damage * (o.clash ? o.win : 1.0);
    }
};

const double skip = -HUGE_VAL;

void select(const Choices& c, const Option& o, const char* id, PlannedSlotAction& a, TurnPlan& plan) {
    const bool hasRule = id && id[0] != '\0';
    if (hasRule && a.ruleId.empty()) ++plan.ruleHitCount;
    const auto& k = c.skill(o);
    a.chosenSkillIndex = o.index;
    a.chosenSkillId = k.id;
    a.targetEnemySlotId = o.target;
    a.useDefenseSkill = k.IsDefense();
    a.tier = hasRule ? DecisionTier::RuleForce : DecisionTier::ClashWin;
    a.kind = o.clash ? ActionKind::Clash : k.IsDefense() ? ActionKind::Guard : ActionKind::Unopposed;
    a.winRate = o.win;
    a.l0WinRate = 0;
    a.expectedDealt = (k.IsAttack() || k.defType == DefenseType::Counter) ? o.damage * (o.clash ? o.win : 1) : 0;
    a.expectedTaken = 0;
    a.netScore = a.expectedDealt;
    a.ruleId = hasRule ? id : "";
    a.reason = hasRule ? (std::string("TACTIC:") + id) : std::string("CLASH_FIRST_YIELD");
}

const Option* defense(const Choices& c, int id) {
    return c.best([&](const Option& o) {
        return c.skill(o).id == id && c.skill(o).IsDefense()
             ? (o.clash && !c.coveredElsewhere(o.target) ? 2.0 + o.win : (o.target >= 0 ? 1.0 : 0.0)) : skip;
    });
}

bool marked(const SkillView& k) {
    return k.HasTag("PrescriptMarked") || k.HasTag("IndexPrescriptTargetMarkToEnemy");
}

bool awakening(const SkillView& k) {
    return k.IsEgo() && k.HasTag("EgoAwakening") && !k.HasTag("EgoCorrosion");
}

const Option* ding(const Choices& c, const ToggleState& state) {
    for (const auto& s : c.snap.mySlots) {
        if (sameOwner(s, c.slot)) { if (s.slotId != c.slot.slotId) return nullptr; break; }
    }
    const auto& u = c.unit;
    const int card = has(u, "HanafudaOne") ? 1 : has(u, "HanafudaTwo") ? 2 : has(u, "HanafudaThree") ? 3 : 0;
    if (!card) return nullptr;
    const char* affinity[] = {"", "wrath", "sloth", "gloom"};
    auto color = [&](const SkillView& k) {
        return k.sinAffinity.empty() ? k.id == 1081300 + card : detail::ToLowerAscii(k.sinAffinity) == affinity[card];
    };
    if (auto o = c.best([&](const Option& o) {
        const auto& k = c.skill(o);
        return k.IsAttack() && !k.IsEgo() && color(k) ? c.value(o) : skip;
    })) return o;
    const auto* combo = u.FindBuff("HanafudaCombo");
    const int points = u.GetBuffPotency("HanafudaCombo") + 2 + int(has(u, "HanafudaMatchedLastTurn"));
    const bool finisher = combo && (points >= 5 || combo->turn == 0);
    if ((state.dingEgoFinisher && finisher) || state.dingEgoRefill) {
        if (auto o = c.best([&](const Option& o) {
            const auto& k = c.skill(o);
            return k.IsAttack() && awakening(k) && color(k) ? c.value(o) : skip;
        })) return o;
    }
    return defense(c, 1081304);
}

int unlock(const UnitView& u) {
    for (int i = 3; i >= 1; --i) if (has(u, "UnlockBuffAlly_" + std::to_string(i))) return i;
    return u.GetBuffStack("UnlockBuff_Base");
}

bool isFavoredClash(const SkillView& k, double win) {
    return k.HasTag("ClashFavored") || k.HasTag("ClashDominating") || win >= 0.55;
}

const Option* bestFreshClash(const Choices& c, bool markedOnly) {
    return c.best([&](const Option& o) {
        const auto& k = c.skill(o);
        if (!k.IsAttack() || k.IsEgo()) return skip;
        if (markedOnly && !marked(k)) return skip;
        if (!o.clash || c.coveredElsewhere(o.target) || c.likelyClashedByFasterNativeAlly(o.target)) return skip;
        auto* foe = c.foe(o);
        const bool target = foe && has(*foe, "IndexPrescriptTargetToEnemy");
        // 若带印记技能本身就能打成优势，优先保留带印记技能。
        const bool favMarked = marked(k) && isFavoredClash(k, o.win);
        return (favMarked ? 500.0 : 0.0) + 1000.0 * o.win + (target ? 20.0 : 0.0) +
               (c.isIncoming(o.target) ? 5.0 : 0.0) + c.value(o) * 0.01;
    });
}

const Option* bestFreshEvade(const Choices& c, int preferredTarget) {
    return c.best([&](const Option& o) {
        const auto& k = c.skill(o);
        if (k.defType != DefenseType::Evade || o.target < 0) return skip;
        if (c.coveredElsewhere(o.target) || c.likelyClashedByFasterNativeAlly(o.target)) return skip;
        if (!o.clash && !c.isIncoming(o.target)) return skip;
        return (o.target == preferredTarget ? 100.0 : 0.0) +
               (c.isIncoming(o.target) ? 20.0 : 0.0) +
               (o.clash ? 10.0 : 0.0) + o.win;
    });
}

// 先优先把技能拼完，再做指令；若指令与拼点冲突则指令让步，但只要带印记技能本身是优势就仍以指令优先；
// 若本槽所有攻击技能接拼点都是劣势（< 0.40）且有可用闪避，则换闪避保命。
struct IndexDecision {
    const Option* option = nullptr;
    const char* ruleId = "id.index_prescript";
    bool yieldedToClash = false;
};

IndexDecision indexCommand(const Choices& c) {
    int pid = c.unit.personalityId;
    const std::string prefix = pid == 10115 ? "IndexPrescriptYi_" : pid == 10314 ? "IndexPrescriptDon_" : "IndexPrescriptFaust_";
    int stage = -1;
    for (int i = 3; i >= 0; --i) if (has(c.unit, prefix + std::to_string(i))) { stage = i; break; }
    if (stage < 0) return {};
    const Option* pick = c.best([&](const Option& o) {
        const auto& k = c.skill(o);
        if (!k.IsAttack()) return skip;
        auto* foe = c.foe(o);
        bool target = foe && has(*foe, "IndexPrescriptTargetToEnemy");
        const bool covered = c.coveredElsewhere(o.target) || c.likelyClashedByFasterNativeAlly(o.target);
        const bool freshClash = o.clash && !covered;
        const bool oneSided = !o.clash || c.oneSidedBehindClash(o.target);
        const double chance = oneSided ? 1.0 : o.win;
        double priority = 0;
        if (stage == 3) {
            if (k.IsEgo()) return skip;
            if (foe && foe->hp > 0 && chance * o.damage >= foe->hp) priority += 2;
            priority += 0.5 * int(target);
        } else if (stage == 2 && pid == 10115) {
            if (k.IsEgo()) return skip;
            if (c.unit.GetBuffStack("StackYisangSpecialSkill") < 9) {
                const int special = std::min(int(k.coins.size()), std::max(0, unlock(c.unit) + k.tier - 2));
                if (!marked(k) && !special) return skip;
                // 带印记技能若为优势或必中单方面，优先指令；否则兼顾赫尔墨斯叠层。
                const double markBonus = (marked(k) && (!o.clash || isFavoredClash(k, o.win))) ? 2.5 : 1.5;
                priority += markBonus * int(marked(k)) + special * chance + 0.5 * int(target);
            } else {
                if (k.id == 1011505) priority += 4;
                priority += int(marked(k)) + int(target);
            }
        } else {
            bool ok = marked(k) && !k.IsEgo();
            if (stage == 2) ok = awakening(k) || (ok && k.tier == 3 && (pid != 10314 || k.id == 1031407));
            if (!ok) return skip;
            priority += int(target) * 4 + chance;
            if (stage == 2 && !k.IsEgo() && chance >= 0.65) priority += 1;
        }
        // 先优先把技能拼完：未被队友占用的新鲜拼点权重(+6)高于指令对象(+4)，
        // 只有在没有空闲拼点需要接时才转打单方面指令对象。
        if (freshClash) priority += 6.0;
        else if (covered) priority -= 0.5;
        if (freshClash && c.isIncoming(o.target)) priority += 0.05;
        return 1000 * priority + c.value(o);
    });

    // 冲突检测：
    // 1) 若指令方案本身已是「优势」新鲜拼点 -> 指令优先，不让步；
    // 2) 若指令方案没去接空闲拼点或拼点劣势，而场上存在优势空闲拼点：
    //    先看带印记技能自己能否打成优势空闲拼点（兼顾拼点+指令），不行再完全让步给最强拼点技能。
    const Option* clash = bestFreshClash(c, false);
    if (clash) {
        const bool pickIsFresh = pick && pick->clash &&
            !c.coveredElsewhere(pick->target) && !c.likelyClashedByFasterNativeAlly(pick->target);
        const bool pickFavored = pickIsFresh && isFavoredClash(c.skill(*pick), pick->win);
        if (!pickFavored) {
            // 两个攻击技能都劣势（最强攻击拼点也 < 0.40）→ 若有闪避则换闪避
            if (clash->win < 0.40 && (!pickIsFresh || pick->win < 0.40)) {
                const int prefTarget = pickIsFresh ? pick->target : clash->target;
                if (const Option* ev = bestFreshEvade(c, prefTarget)) {
                    return {ev, "", true};
                }
            }
            const bool targetConflict = !pickIsFresh && clash->win >= 0.45;
            const bool skillConflict = pickIsFresh && pick->win < 0.55 &&
                isFavoredClash(c.skill(*clash), clash->win) && clash->win >= pick->win + 0.20;
            if (targetConflict || skillConflict) {
                const Option* markedClash = bestFreshClash(c, true);
                if (markedClash && isFavoredClash(c.skill(*markedClash), markedClash->win)) {
                    return {markedClash, "id.index_prescript", false};
                }
                return {clash, "", true};
            }
        }
    }
    return {pick, "id.index_prescript", false};
}

double huntScore(const Choices& c, const Option& o) {
        const auto& k = c.skill(o);
        auto* foe = c.foe(o);
        if (!foe || !o.clash || !k.IsAttack() || k.IsEgo()) return skip;
        if (c.unit.personalityId == 10716) {
            if (foe->GetBuffStack("DuelEdgeAlly") != 5 || (k.id != 1071603 && k.id != 1071606)) return skip;
            return c.value(o);
        }
        if (!has(*foe, "TeachersPreyRodion") || k.id / 100 != 10916) return skip;
        SkillView adjusted = k;
        double multiplier = 1.15;
        if (k.id == 1091607) {
            for (auto& coin : adjusted.coins) ++coin.power;
            if (c.unit.GetBuffStack("AccelBullet") > 0) for (auto& coin : adjusted.coins) ++coin.power;
            if (foe->maxHp > 0 && foe->hp * 2 <= foe->maxHp) multiplier *= 1.5;
        }
        auto* es = c.snap.FindEnemySlot(o.target)->GetEnemyPlannedSkill();
        return multiplier * EstimateClashDamage(adjusted, *es, c.unit, *foe);
}

void assignHunts(const Snapshot& snap, const CompiledRulePass& pass, TurnPlan& plan) {
    struct Candidate { size_t slot; Option option; double score; };
    std::vector<Candidate> candidates;
    for (size_t i = 0; i < snap.mySlots.size(); ++i) {
        const auto& s = snap.mySlots[i];
        auto* u = snap.FindUnitForSlot(s);
        if (!u || !u->IsActionable() || (u->personalityId != 10916 && u->personalityId != 10716)) continue;
        Choices c(snap,s,*u,pass,plan);
        if (const auto* o = c.best([&](const Option& x){return huntScore(c,x);}))
            candidates.push_back({i,*o,huntScore(c,*o)});
    }
    std::stable_sort(candidates.begin(),candidates.end(),[](const Candidate& a,const Candidate& b){return a.score > b.score;});
    std::set<int> claimed;
    for (const auto& item : candidates) {
        const auto& target = item.option;
        if (claimed.count(target.target)) continue;
        auto& slot = snap.mySlots[item.slot];
        Choices c(snap,slot,*snap.FindUnitForSlot(slot),pass,plan);
        // Free the requested clash before claiming it. Preserve another rule's committed action.
        std::vector<std::pair<size_t,Option>> moves;
        bool free = true;
        if (c.coveredElsewhere(target.target)) {
            for (size_t j = 0; j < plan.actions.size(); ++j) {
                const auto& a = plan.actions[j];
                if (j == item.slot || a.targetEnemySlotId != target.target ||
                    (a.kind != ActionKind::Clash && a.kind != ActionKind::RuleForce)) continue;
                auto* u = snap.FindUnitForSlot(snap.mySlots[j]);
                if (!u || !a.ruleId.empty()) { free = false; break; }
                Choices other(snap,snap.mySlots[j],*u,pass,plan);
                const Option* alt = other.best([&](const Option& o) {
                    if (o.target < 0 || o.target == target.target || claimed.count(o.target) ||
                        other.coveredElsewhere(o.target) || other.skill(o).IsEgo() || !other.skill(o).IsAttack()) return skip;
                    return other.value(o);
                });
                if (!alt) {
                    // A later, faster hunter can take this redirect after the former attacker has selected.
                    auto* e = snap.FindEnemySlot(target.target);
                    if (j < item.slot && e && e->GetEnemyPlannedSkill() && !e->GetEnemyPlannedSkill()->targetFixed &&
                        slot.speed > e->speed && snap.encounterType == EncounterType::AbnormalityFocused) {
                        if (auto* previous = other.current(a)) {
                            auto oneSided = *previous;
                            oneSided.clash = false; oneSided.win = 0.0;
                            moves.emplace_back(j,oneSided);
                            continue;
                        }
                    }
                    free = false; break;
                }
                moves.emplace_back(j,*alt);
            }
        }
        if (!free) continue;
        for (const auto& move : moves) {
            const auto& s = snap.mySlots[move.first];
            Choices other(snap,s,*snap.FindUnitForSlot(s),pass,plan);
            select(other,move.second,"id.thumb_hunt",plan.actions[move.first],plan);
        }
        select(c,target,"id.thumb_hunt",plan.actions[item.slot],plan);
        claimed.insert(target.target);
    }
}

int setupSkill(const Choices& c) {
    const auto& u = c.unit;
    switch (u.personalityId) {
    case 10110: case 10514: {
        int butterflies = 0, longBullets = 0, shortBullets = 0;
        for (const auto& a : c.plan.actions) {
            const auto* s = c.snap.FindMySlot(a.mySlotId);
            if (!s || !sameOwner(*s,c.slot)) continue;
            switch (a.chosenSkillId) {
            case 1011001: butterflies += 2; break;
            case 1011002: butterflies += 6; break;
            case 1011003: butterflies += 8; break;
            case 1051401: longBullets += 2; break;
            case 1051402: shortBullets += 3; break;
            case 1051403:
                if (u.GetBuffStack("MeursaultSporeBulletLong") > 2) longBullets += 3;
                ++shortBullets;
                break;
            }
        }
        if (u.personalityId == 10110) {
            const int stock = u.GetBuffPotency("BulletLament") + u.GetBuffTurn("BulletLament");
            return stock < std::max(1,butterflies) ? 1011004 : 0;
        }
        const int lng = u.GetBuffStack("MeursaultSporeBulletLong"), sh = u.GetBuffStack("MeursaultSporeBulletShort");
        return lng + sh == 0 || lng < longBullets || sh < shortBullets ? 1051404 : 0;
    }
    case 10611: return hasDefense(c.slot, 1061107) && !has(u, "FullReloadConsumed") ? 1061107 : 0;
    case 10916: {
        int stock = u.GetBuffStack("AccelBullet");
        const bool lowCost = u.GetBuffStack("FutureEyeOnRodion") < 4;
        return stock < 5 && (stock <= 1 || (lowCost && c.plan.actions.size() > 1)) ? 1091604 : 0;
    }
    case 10213:
        for (const auto& s : c.snap.mySlots) if (sameOwner(s, c.slot)) {
            auto* a = c.plan.FindActionForSlot(s.slotId);
            if (a && a->chosenSkillId == 1021305) return 0;
        }
        return u.GetBuffStack("ArrowShiFau") > 0 && !has(u, "SnipingArrowMode") ? 1021304 : 0;
    default: return 0;
    }
}

int convertSkill(const Choices& c) {
    if (hasS3(c.slot)) return 0;
    const auto& u = c.unit;
    switch (u.personalityId) {
    case 10216: return u.GetBuffStack("StigmaWorkshopCelloCaseOne") >= 30 && !has(u, "CaseOverheating") ? 1021604 : 0;
    case 11216: return u.GetBuffStack("StigmaWorkshopHandStep1") >= 30 ? 1121604 : 0;
    case 10306: case 10715: case 10814: case 11012: case 11115:
        if (c.snap.envyAbsoluteResonanceTotal < 6) return 0;
        for (const auto& entry : c.pass.effectiveThreatIndex)
            if (contains(entry.second, c.slot.slotId)) return u.personalityId * 100 + 4;
    }
    return 0;
}

bool isMiddle(int pid) {
    return pid == 10306 || pid == 10715 || pid == 10814 || pid == 11012 || pid == 11115;
}

bool needsIdentityPass(int pid) {
    switch (pid) {
    case 10110: case 10115: case 10212: case 10213: case 10214: case 10216:
    case 10314: case 10512: case 10514: case 10611: case 10710: case 10716:
    case 10813: case 10916: case 11216: return true;
    default: return isMiddle(pid);
    }
}

bool supportReady(const Choices& c) {
    for (const auto& k : c.slot.availableSkills)
        if (k.id == 1021204 && k.usable && k.HasTag("SupportDefenseReady")) return true;
    if (!c.snap.hasThreatData) return false;
    for (const auto& entry : c.pass.effectiveThreatIndex) {
        auto* e = c.snap.FindEnemySlot(entry.first);
        if (!e || !e->GetEnemyPlannedSkill() || !e->GetEnemyPlannedSkill()->IsAttack() ||
            c.coveredElsewhere(e->slotId)) continue;
        for (int target : entry.second) {
            const auto* ally = c.snap.FindMySlot(target);
            if (ally && !sameOwner(*ally,c.slot)) return true;
        }
    }
    return false;
}

struct CountGrant { int skill; bool sinking; int hit, amount; };
constexpr CountGrant grants[] = {
#include "../../generated/count_grants.inc"
};

int remaining(const SkillView& k, bool sinking, int count) {
    if (count <= 0 || k.defType == DefenseType::Evade || k.defType == DefenseType::Guard) return count;
    const auto& seq = sinking ? k.sinkingSequence : k.ruptureSequence;
    if (!seq.empty()) {
        for (int amount : seq) { count += amount; if (count <= 0) return 0; }
        return count;
    }
    if (sinking && k.HasTag("SinkingDeluge")) return 0;
    const auto* first = std::lower_bound(std::begin(grants), std::end(grants), k.id,
        [](const CountGrant& g, int id){return g.skill < id;});
    const int hits = std::max(1, int(k.coins.size()));
    for (int n = 0; n <= hits; ++n) {
        if (n && --count <= 0) return 0;
        for (auto* g = first; g != std::end(grants) && g->skill == k.id; ++g)
            if (g->sinking == sinking && g->hit == n) count += g->amount;
    }
    return count;
}

using Ledger = std::map<const UnitView*, std::pair<int,int>>;
struct Impact {
    std::vector<const UnitView*> targets;
    bool rupture = false, sinking = false;
};

Impact impact(const Choices& c, const Option& o, const Ledger& ledger) {
    Impact out;
    const auto& k = c.skill(o);
    if (k.IsAttack() || (k.defType == DefenseType::Counter && o.clash)) {
        if (auto* foe = c.foe(o)) out.targets.push_back(foe);
    }
    if (k.defType == DefenseType::Counter && !o.clash && c.unit.remainingCounters > 0) {
        for (const auto& t : c.pass.effectiveThreatIndex) {
            if (!contains(t.second, c.slot.slotId) || c.coveredElsewhere(t.first)) continue;
            auto* s = c.snap.FindEnemySlot(t.first);
            if (!s || !s->GetEnemyPlannedSkill() || !s->GetEnemyPlannedSkill()->IsAttack()) continue;
            auto* foe = c.snap.FindUnitForSlot(*s);
            if (foe && std::find(out.targets.begin(),out.targets.end(),foe) == out.targets.end()) out.targets.push_back(foe);
        }
    }
    for (auto* t : out.targets) {
        auto it = ledger.find(t);
        if (it == ledger.end()) continue;
        const auto [r,s] = it->second;
        out.rupture |= r > 0 && remaining(k, false, r) == 0;
        out.sinking |= s > 0 && remaining(k, true, s) == 0;
    }
    return out;
}

void protectCounts(const Snapshot& snap, const ToggleState& state, const CompiledRulePass& pass, TurnPlan& plan) {
    const bool rupture = enabled(state, "team.rupture_count"), sinking = enabled(state, "team.sinking_count");
    Ledger ledger;
    for (const auto& u : snap.units) if (!u.isAlly && u.alive) {
        auto r = rupture ? u.GetBuffTurn("Burst") : 0, s = sinking ? u.GetBuffTurn("Sinking") : 0;
        if (r > 0 || s > 0) ledger[&u] = {r,s};
    }
    if (ledger.empty()) return;
    std::vector<size_t> order(plan.actions.size());
    std::iota(order.begin(),order.end(),0);
    std::stable_sort(order.begin(),order.end(),[&](size_t a,size_t b){return snap.mySlots[a].speed > snap.mySlots[b].speed;});
    std::map<const UnitView*,std::pair<int,int>> deferred;
    int groupSpeed = order.empty() ? 0 : snap.mySlots[order.front()].speed;
    for (auto idx : order) {
        auto& a = plan.actions[idx];
        const auto& slot = snap.mySlots[idx];
        if (slot.speed != groupSpeed) {
            for (const auto& item : deferred) {
                auto& counts = ledger.at(item.first);
                if (counts.first > 0) counts.first += item.second.first;
                if (counts.second > 0) counts.second += item.second.second;
            }
            deferred.clear();
            groupSpeed = slot.speed;
        }
        auto* u = snap.FindUnitForSlot(slot);
        if (!u || !u->IsActionable() || a.chosenSkillIndex < 0) continue;
        Choices c(snap,slot,*u,pass,plan);
        auto* pick = c.current(a);
        if (!pick) continue;
        auto eff = impact(c,*pick,ledger);
        if ((eff.rupture || eff.sinking) && (state.protectCountsFirst || a.ruleId != "id.index_prescript")) {
            bool cover = pick->clash && !c.coveredElsewhere(pick->target);
            auto* better = c.best([&](const Option& o) {
                const auto& k = c.skill(o);
                if (k.IsEgo() && o.index != pick->index) return skip;
                bool saves = cover && o.clash && o.target == pick->target;
                if (cover && !state.protectCountsFirst && !saves) return skip;
                if (o.target < 0 && snap.encounterType != EncounterType::AbnormalityFocused) return skip;
                const auto other = impact(c,o,ledger);
                if (other.rupture || other.sinking) return skip;
                return (saves ? 10000.0 : 0.0) + (k.IsAttack() ? 1000 : 0)
                       + (o.target == pick->target && o.target >= 0 ? 100 : 0)
                       + (o.clash ? 10 : 0) + std::min(9.0,c.value(o) / 100);
            });
            if (better) {
                select(c,*better,eff.rupture ? "team.rupture_count" : "team.sinking_count",a,plan);
                pick = better;
                eff = impact(c,*pick,ledger);
            }
        }
        for (auto* t : eff.targets) {
            auto it = ledger.find(t);
            if (it == ledger.end()) continue;
            auto& [r,s] = it->second;
            // An uncertain retaliation can consume layers, but cannot guarantee replenishment.
            bool conditional = eff.targets.size() > 1 || (c.skill(*pick).defType == DefenseType::Counter && !pick->clash);
            int nr = remaining(c.skill(*pick),false,r), ns = remaining(c.skill(*pick),true,s);
            // Equal speed gives no guaranteed order. Only slower slots can rely on a net grant.
            if (!conditional) {
                auto& later = deferred[t];
                later.first += std::max(0,nr-r);
                later.second += std::max(0,ns-s);
            }
            r = std::min(r,nr);
            s = std::min(s,ns);
        }
    }
}

} // namespace

bool AllowLegacySetup(const Snapshot& snap, const SlotView& slot, const UnitView* unit,
                      const std::string& rule, const ToggleState& state, const TurnPlan& plan) {
    if (!unit) return true;
    // These setups compare slots or require the full team's completed plan.
    if (rule == "id.faust_10212_s3_2" || rule == "id.meursault_10512" ||
        (rule == "id.heathcliff_10710_dullahan" && !has(*unit,"NightPathfinding"))) return false;
    bool conversion = rule == "id.don_10315" || rule == "id.rodion_10902" ||
                      (rule == "id.heathcliff_10710_dullahan" && has(*unit,"NightPathfinding"));
    if (!conversion) return true;
    if (hasS3(slot)) return false;
    int skill = unit->personalityId * 100 + 4;
    if (!hasDefense(slot, skill)) return false;
    for (const auto& a : plan.actions) {
        auto* s = snap.FindMySlot(a.mySlotId);
        if (s && sameOwner(*s,slot) && a.ruleId == rule) return false;
    }
    return true;
}

void ApplyTacticalRules(const Snapshot& snap, const ToggleState& state, const CompiledRulePass& pass, TurnPlan& plan) {
    if (!snap.hasBuffData || !state.masterEnabled || plan.bypassedToNative) return;
    if (enabled(state,"id.thumb_hunt") && snap.hasThreatData) assignHunts(snap,pass,plan);
    std::map<const UnitView*, std::pair<double,size_t>> startup;
    std::map<size_t,std::pair<int,const char*>> setupIds;
    std::map<const UnitView*,int> conversions;
    std::set<const UnitView*> prescriptCommitted;
    std::set<const UnitView*> prescriptGuardFirst;
    for (size_t i = 0; i < plan.actions.size(); ++i) {
        auto& a = plan.actions[i];
        const auto& slot = snap.mySlots[i];
        auto* u = snap.FindUnitForSlot(slot);
        if (!u || !u->IsActionable() || !needsIdentityPass(u->personalityId)) continue;
        Choices c(snap,slot,*u,pass,plan);
        const int pid = u->personalityId;
        const Option* pick = nullptr;
        const char* id = nullptr;
        int setup = 0;
        if ((pid == 10115 || pid == 10314 || pid == 10214) && enabled(state,"id.index_prescript")) {
            auto idxDec = indexCommand(c);
            id = idxDec.ruleId;
            pick = idxDec.option;
            if (pick && !idxDec.yieldedToClash) prescriptCommitted.insert(u);
            bool guardFirst = (pid == 10115 && state.indexYiGuardFirst) || (pid == 10314 && state.indexDonGuardFirst);
            if (guardFirst) prescriptGuardFirst.insert(u);
            if ((guardFirst || !pick) && !idxDec.yieldedToClash) {
                id = "id.index_prescript";
                if (pid == 10115 && unlock(*u) < 2 && !has(*u,"IndexEvadeConsumed")) setup = 1011504;
                if (pid == 10314 && unlock(*u) < 3 && hasDefense(slot,1031408)) setup = 1031408;
                else if (pid == 10314 && unlock(*u) == 0) setup = 1031404;
            }
        } else if (pid == 10813 && enabled(state,"id.ding_cards")) {
            id = "id.ding_cards"; pick = ding(c,state);
        } else if (pid == 10512 && enabled(state,"id.thumb_overheat") && has(*u,"BeastEyesAlly") && snap.hasThreatData) {
            auto* base = c.current(a);
            if (base && base->clash && c.skill(*base).IsAttack() && !c.skill(*base).IsEgo() &&
                !c.skill(*base).HasTag("ClashNeutral") && !c.skill(*base).HasTag("ClashFavored") &&
                !c.skill(*base).HasTag("ClashDominating") &&
                (c.skill(*base).HasTag("ClashDisadvantage") || base->win < 0.40)) {
                id = "id.thumb_overheat";
                for (const auto& o : c.options) if (o.target == base->target && o.clash && c.skill(o).id == 1051204) pick = &o;
            }
        }
        if (!pick && !setup && pid == 10212 && enabled(state,"id.faust_10212_s3_2") && !hasS3(slot) &&
            u->GetBuffStack("EnhanceZilu") >= 10 && supportReady(c)) {
            setup = 1021204; id = "id.faust_10212_s3_2";
        }
        if (!pick && !setup && enabled(state,"gen.defense_s3")) {
            if (int converted = convertSkill(c)) {
                if (conversions[u] < (isMiddle(pid) ? 2 : 1)) {
                    id = "gen.defense_s3"; pick = defense(c,converted);
                    if (pick) ++conversions[u];
                }
            }
        }
        if (!pick && !setup && a.ruleId.empty()) {
            if (pid == 10710 && enabled(state,"id.heathcliff_10710_dullahan") && !has(*u,"NightPathfinding")) {
                setup = 1071004; id = "id.heathcliff_10710_dullahan";
            } else if (pid == 10512 && enabled(state,"id.meursault_10512") && snap.round == 1 &&
                       !u->reloadTriggered && !has(*u,"BulletPropellantSpecialAlly") && !hasS3(slot)) {
                setup = 1051204; id = "id.meursault_10512";
            } else if (enabled(state,"id.defense_setup")) {
                setup = setupSkill(c);
                if (setup) id = "id.defense_setup";
            }
        }
        if (pick) select(c,*pick,id,a,plan);
        if (setup && defense(c,setup)) {
            // Save a marked command or a valuable attack when another slot can perform startup.
            double cost = (pick ? 1000 : 0) + a.expectedDealt + (hasS3(slot) ? 20 : 0);
            setupIds[i] = {setup,id};
            auto it = startup.find(u);
            if (it == startup.end() || it->second.first > cost) startup[u] = {cost,i};
        }
    }
    for (const auto& entry : startup) {
        size_t i = entry.second.second;
        auto [skill,id] = setupIds[i];
        // 指令优先模式：只要本回合已有任一行动槽在执行指令，未带印记的其它槽位就不要强行切守备/闪避吃业。
        if (std::string(id) == "id.index_prescript" &&
            !prescriptGuardFirst.count(entry.first) &&
            prescriptCommitted.count(entry.first)) {
            continue;
        }
        Choices c(snap,snap.mySlots[i],*entry.first,pass,plan);
        if (auto o = defense(c,skill)) select(c,*o,id,plan.actions[i],plan);
    }
    protectCounts(snap,state,pass,plan);
}
} // namespace smartp
