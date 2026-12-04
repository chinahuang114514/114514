#pragma once

namespace smartp {

struct SkillView;

// 用 SkillModel.HasKeyword(SKILL_KEYWORD) 补上技能关键字标记。
// 关键字值不写死，运行时从枚举按名字取，游戏更新改号也不会失效。
void ApplySkillKeywordTags(SkillView& skill, void* skillModel) noexcept;

// 从 UnitSinModel._currentAction._systemAbilityDetail._activatedAbilityList 读取
// 运行时真正的食指指令印记（BAS_IndexFingerMissionAction，对应 IndexUtility.IsMarkedAction）。
void ApplyUnitSinMarkTags(SkillView& skill, void* unitSinModel) noexcept;

}  // namespace smartp