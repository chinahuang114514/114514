"""Run decision regressions against the shipped Windows plugin and its text protocol."""
import copy
import json
import os
import subprocess
import sys
import tempfile
from pathlib import Path

EXE = Path(sys.argv[1]).resolve()
passed = 0

def skill(i, power=8, tier=1, kind="Attack", hits=1, **extra):
    return dict(id=i, basePower=power, tier=tier, defType=kind,
                coins=[dict(op="Add", power=1)] * hits, **extra)

def buff(keyword, stack=1, turn=0):
    return dict(keyword=keyword, stack=stack, turn=turn)

def turn(pid, skills, buffs=(), foe_buffs=(), incoming=True):
    ally = dict(instanceId=1, personalityId=pid, isAlly=True, buffs=list(buffs), sp=35, hp=100, maxHp=100)
    foe = dict(instanceId=2, isAlly=False, buffs=list(foe_buffs), hp=50, maxHp=100)
    slot = dict(slotId=10, ownerInstanceId=1, ownerPersonalityId=pid, speed=6, availableSkills=skills)
    enemy = dict(slotId=20, ownerInstanceId=2, speed=3, currentTargetSlotIds=[10] if incoming else [],
                 enemyPlannedSkill=skill(900001, 3))
    return dict(round=3, encounterType="AbnormalityFocused", units=[ally, foe], mySlots=[slot], enemySlots=[enemy])

def run(s, priorities=None, rules=None, mode="win", master=True):
    with tempfile.TemporaryDirectory() as profile:
        ini = "[general]\nmaster=%d\n[priorities]\n" % master
        ini += "".join("%s=%d\n" % item for item in (priorities or {}).items())
        ini += "[rules]\n" + "".join("%s=%d\n" % item for item in (rules or {}).items())
        Path(profile, "toggles.ini").write_text(ini, encoding="utf-8")
        res = subprocess.run([str(EXE), "--plugin"], input="TURN\t%s\t%s\nSTOP\n" % (mode, json.dumps(s)),
            capture_output=True, text=True, encoding="utf-8", timeout=8,
            env={**os.environ, "SMARTP_PLUGIN_DATA": profile, "LOCALAPPDATA": profile}, check=True)
        lines = res.stdout.splitlines()
        assert lines[0] == "READY\t1" and lines[1].startswith("PLAN\t"), lines
        return json.loads(lines[1].split("\t", 1)[1])

def check(name, value, detail=None):
    assert value, (name, detail)
    global passed
    passed += 1

def expect(name, s, rule, id=None, **args):
    a = run(s, **args)["actions"][0]
    check(name, a["rule"] == rule and (id is None or a["skill"] == id), a)
    return a

def doubles(s):
    s = copy.deepcopy(s)
    s["mySlots"].append(dict(s["mySlots"][0], slotId=11))
    return s

normal = skill(1081302, 19, 2, sinAffinity="SLOTH")
counter = skill(1081304, 4, kind="Counter")
ego = skill(2080501, 40, sinAffinity="WRATH", tags=["EgoAwakening"])
ding = turn(10813, [normal, counter, ego], [buff("HanafudaOne"),buff("HanafudaCombo",3,2)])
expect("finisher", ding, "id.ding_cards", ego["id"])
expect("independent finisher switch", ding, "id.ding_cards", counter["id"], priorities={"ding_ego_finisher":0})
basic = copy.deepcopy(ding)
basic["mySlots"][0]["availableSkills"].append(skill(1081301, 2, sinAffinity="WRATH"))
expect("matching basic first", basic, "id.ding_cards", 1081301)
refill = copy.deepcopy(ding)
refill["units"][0]["buffs"][1] = buff("HanafudaCombo",1,2)
expect("only refill enabled", refill, "id.ding_cards", ego["id"], priorities={"ding_ego_finisher":0,"ding_ego_refill":1})
expect("refill disabled", refill, "id.ding_cards", 1081304)
refill["units"][0]["buffs"][1]["turn"] = 0
expect("finisher at zero remaining turns", refill, "id.ding_cards", ego["id"])
noego = copy.deepcopy(ding)
noego["mySlots"][0]["availableSkills"][2]["usable"] = False
expect("unavailable EGO", noego, "id.ding_cards", 1081304)
actions = run(doubles(ding))["actions"]
check("only leftmost card slot", actions[0]["skill"] == ego["id"] and actions[1]["skill"] != ego["id"] and actions[1]["rule"] != "id.ding_cards", actions)
check("disabled rule cannot spend EGO", run(ding,rules={"id.ding_cards":0})["actions"][0]["skill"] != ego["id"])
check("master bypass", run(ding,master=False)["native"])

converted = turn(10216,[skill(1021601,20),skill(1021604,2,kind="Counter")],[buff("StigmaWorkshopCelloCaseOne",30)])
expect("eligible conversion", converted,"gen.defense_s3",1021604)
regular = copy.deepcopy(converted)
regular["mySlots"][0]["availableSkills"].append(skill(1021603,40,3))
check("ordinary S3 veto", run(regular)["actions"][0]["skill"] == 1021603)
regular["mySlots"][0]["availableSkills"][2]["usable"] = False
expect("unusable S3 does not veto", regular,"gen.defense_s3",1021604)
converted["units"][0]["buffs"].append(buff("CaseOverheating"))
check("overheated cello case",run(converted)["actions"][0]["rule"] != "gen.defense_s3")

idx = turn(10115,[skill(1011501,7,tags=["PrescriptMarked"]),skill(1011502,35,2),skill(1011504,2,kind="Evade")],
           [buff("IndexPrescriptYi_0")],[buff("IndexPrescriptTargetToEnemy")])
expect("Yi command",idx,"id.index_prescript",1011501)
expect("Yi guard",idx,"id.index_prescript",1011504,priorities={"index_yi_guard_first":1})
expect("Don preference independent",idx,"id.index_prescript",1011501,priorities={"index_don_guard_first":1})
actions=run(doubles(idx),priorities={"index_yi_guard_first":1})["actions"]
check("only one unlock",sorted(a["skill"] for a in actions)==[1011501,1011504],actions)
don=turn(10314,[skill(1031407,10,3,tags=["PrescriptMarked"]),skill(1031408,4,kind="Counter")],[buff("IndexPrescriptDon_2"),buff("UnlockBuffAlly_2")])
expect("Don manifested S3",don,"id.index_prescript",1031407)
expect("Don unlock independently",don,"id.index_prescript",1031408,priorities={"index_don_guard_first":1})

hunt=turn(10916,[skill(1091601,10),skill(1091607,14,3,hits=3)],[buff("AccelBullet",3)],[buff("TeachersPreyRodion")])
expect("marked execution clash",hunt,"id.thumb_hunt",1091607,mode="damage")
hunt["units"][1]["buffs"]=[buff("TeachersPrey")]
check("enemy-only prey ignored",run(hunt)["actions"][0]["rule"] != "id.thumb_hunt")
hunt["units"][1]["buffs"]=[buff("TeachersPreyRodion")]
hunt["enemySlots"][0]["currentTargetSlotIds"]=[99]
hunt["enemySlots"][0]["enemyPlannedSkill"]["targetFixed"]=True
check("unredirectable clash",run(hunt)["actions"][0]["rule"] != "id.thumb_hunt")

heat=turn(10512,[skill(1051201,15,tags=["ClashDisadvantage"]),skill(1051204,3,kind="Counter")],[buff("BeastEyesAlly")])
expect("overheat disadvantage",heat,"id.thumb_overheat",1051204)
heat["mySlots"][0]["availableSkills"][0]["tags"]=["ClashNeutral"]
check("neutral holds",run(heat)["actions"][0]["skill"]==1051201)
heat["mySlots"][0]["availableSkills"][0]["tags"]=["ClashDisadvantage"]
heat["units"][0]["buffs"]=[]
check("no overheat",run(heat)["actions"][0]["skill"]==1051201)

butterfly=turn(10110,[skill(1011001,20),skill(1011004,2,kind="Guard",canDuel=False)],[buff("BulletLament",0,0)])
actions=run(doubles(butterfly))["actions"]
check("single reload",sum(a["rule"]=="id.defense_setup" for a in actions)==1,actions)
butterfly["units"][0]["buffs"]=[buff("BulletLament",0,10)]
check("second pool still has bullets",run(butterfly)["actions"][0]["skill"]==1011001)

for status,key,rule in [("Burst","ruptureSequence","team.rupture_count"),("Sinking","sinkingSequence","team.sinking_count")]:
    unsafe=skill(1000001,30,hits=3,**{key:[-1,-1,-1,3]})
    safe=skill(1000002,8,**{key:[1,-1]})
    guard=skill(1000004,1,kind="Evade",canDuel=False)
    s=turn(10000,[unsafe,safe,guard],foe_buffs=[buff(status,5,2)])
    expect(status+" breaks before late grant",s,rule,1000002)
    check(status+" switch off",run(s,rules={rule:0})["actions"][0]["skill"]==1000001)
    s["mySlots"][0]["availableSkills"]=[unsafe,guard]
    check(status+" protection keeps only intercept",run(s)["actions"][0]["skill"]==1000001)
    expect(status+" preserve counts first",s,rule,1000004,priorities={"protect_counts_first":1})
    s["mySlots"][0]["availableSkills"][1]=skill(1000004,1,kind="Counter",canDuel=False,hits=2)
    check(status+" empty counter still retaliates",run(s,priorities={"protect_counts_first":1})["actions"][0]["skill"]==1000001)
    s["enemySlots"][0]["currentTargetSlotIds"]=[]
    a=expect(status+" empty defense in focused battle",s,rule,1000004,priorities={"protect_counts_first":1})
    check("explicit empty target",a["target"]==-1,a)

faust = turn(10212,[skill(1021201,21),skill(1021204,3,kind="Counter")],[buff("EnhanceZilu",10)])
check("Faust needs eligible ally",run(faust)["actions"][0]["rule"] != "id.faust_10212_s3_2")
faust["mySlots"][0]["availableSkills"][1]["tags"]=["SupportDefenseReady"]
expect("confirmed support",faust,"id.faust_10212_s3_2",1021204)
faust["mySlots"][0]["availableSkills"].append(skill(1021203,25,3))
check("support veto when S3 is usable",run(faust)["actions"][0]["skill"]==1021203)
wild=turn(10710,[skill(1071003,21,3),skill(1071004,3,kind="Counter")])
expect("mount with S3 in hand",wild,"id.heathcliff_10710_dullahan",1071004)
wild["units"][0]["buffs"]=[buff("NightPathfinding")]
check("stay mounted with S3",run(wild)["actions"][0]["skill"]==1071003)
wild["mySlots"][0]["availableSkills"][0]=skill(1071001,20)
expect("mounted followup",wild,"id.heathcliff_10710_dullahan",1071004)
wild["units"][0]["sp"]=14
check("keep horse below 15 SP",run(wild)["actions"][0]["skill"]==1071001)
wasp=turn(10514,[skill(1051402,20,2),skill(1051404,1,kind="Evade",canDuel=False)],
          [buff("MeursaultSporeBulletLong",10),buff("MeursaultSporeBulletShort",1)])
expect("reload missing short rounds",wasp,"id.defense_setup",1051404)
duel=turn(10716,[skill(1071601,23),skill(1071603,10,3)],foe_buffs=[buff("DuelEdgeAlly",5)])
expect("five duel edge",duel,"id.thumb_hunt",1071603)
duel["units"][1]["buffs"]=[buff("TeachersPreyRodion")]
check("Heathcliff uses own mark",run(duel)["actions"][0]["rule"]!="id.thumb_hunt")
parts=turn(10916,[skill(1091601,15),skill(1091607,20,3)],buffs=[buff("AccelBullet",4)])
parts["units"].append(dict(parts["units"][1], instanceId=3, buffs=[buff("TeachersPreyRodion")]))
parts["enemySlots"].append(dict(parts["enemySlots"][0], slotId=21, partInstanceId="3"))
a=expect("marked boss part",parts,"id.thumb_hunt",1091607)
check("preserve part target",a["target"]==21,a)
two=doubles(turn(10916,[skill(1091601,12)],buffs=[buff("AccelBullet",4)],foe_buffs=[buff("TeachersPreyRodion")]))
two["mySlots"][1]["availableSkills"]=[skill(1091607,20,3,hits=3)]
actions=run(two)["actions"]
check("highest damage slot takes the clash",actions[1]["skill"]==1091607 and actions[1]["kind"]==1
      and actions[0]["kind"]!=1,actions)

ledger=turn(10000,[skill(1000001,20,ruptureSequence=[-1,-1,-1,2]),skill(1000002,8,ruptureSequence=[-1])],
            foe_buffs=[buff("Burst",6,3)], incoming=False)
ledger["mySlots"].append(dict(ledger["mySlots"][0],slotId=11,speed=8,
    availableSkills=[skill(1000003,10,ruptureSequence=[3,-1])]))
check("faster teammate supplies before slow multi-hit",run(ledger)["actions"][0]["skill"]==1000001)
ledger["mySlots"][1]["speed"]=2
expect("later teammate cannot rescue broken stack",ledger,"team.rupture_count",1000002)
ledger["mySlots"].reverse()
ledger["mySlots"][0]["speed"]=ledger["mySlots"][1]["speed"]
actions=run(ledger)["actions"]
check("uncertain tie cannot guarantee the grant",actions[1]["skill"]==1000002,actions)
idx["units"][0]["buffs"]=[buff("IndexPrescriptYi_0"),buff("IndexPrescriptTargetMarkToEnemy"),buff("UnlockBuffAlly_2")]
idx["mySlots"][0]["availableSkills"][0]["tags"]=[]
check("unit marker alone does not mark skills",run(idx)["actions"][0]["rule"]!="id.index_prescript")

# Regression: duplicate skill IDs in one slot must pick the exact marked index (top vs bottom)
dup_id = turn(10115,[skill(1011501,10),skill(1011501,10,tags=["PrescriptMarked"]),skill(1011504,2,kind="Evade")],
              [buff("IndexPrescriptYi_0")],[buff("IndexPrescriptTargetToEnemy")])
a = expect("marked duplicate skill index",dup_id,"id.index_prescript",1011501)
check("picks exact marked index 1",a["index"]==1,a)

# Regression: multi-slot command-first must NOT force Evade on an unmarked second slot when slot 1 commits prescript
multi_yi = turn(10115,[skill(1011501,7,tags=["PrescriptMarked"]),skill(1011503,35,3),skill(1011504,2,kind="Evade")],
                [buff("IndexPrescriptYi_1"),buff("UnlockBuffAlly_1")],[buff("IndexPrescriptTargetToEnemy")])
multi_yi["mySlots"].append(dict(multi_yi["mySlots"][0],slotId=11,
    availableSkills=[skill(1011502,20,2),skill(1011501,10,1),skill(1011504,2,kind="Evade")]))
actions = run(multi_yi)["actions"]
check("slot 10 executes marked prescript",actions[0]["rule"]=="id.index_prescript" and actions[0]["skill"]==1011501,actions)
check("unmarked slot 11 does not force evade when command-first",actions[1]["skill"]!=1011504,actions)

# Regression: Yi_2 prefers marked enemy target (IndexPrescriptTargetToEnemy) both while stacking and at 9 stacks
yi2 = turn(10115,[skill(1011501,10,1,hits=2),skill(1011502,14,2,hits=3,tags=["PrescriptMarked"])],
           [buff("IndexPrescriptYi_2"),buff("UnlockBuffAlly_2"),buff("StackYisangSpecialSkill",4)])
yi2["units"].append(dict(yi2["units"][1],instanceId=3,buffs=[buff("IndexPrescriptTargetToEnemy")]))
yi2["enemySlots"].append(dict(yi2["enemySlots"][0],slotId=21,ownerInstanceId=3))
a = expect("Yi_2 stacking hits marked foe",yi2,"id.index_prescript",1011502)
check("Yi_2 stacking target is marked slot 21",a["target"]==21,a)
yi2["units"][0]["buffs"][2] = buff("StackYisangSpecialSkill",9)
yi2["mySlots"][0]["availableSkills"] = [skill(1011502,14,2,hits=3),skill(1011505,18,3,hits=4)]
a = expect("Yi_2 9-stack picks Furioso-Replica",yi2,"id.index_prescript",1011505)
check("Yi_2 9-stack target is marked slot 21",a["target"]==21,a)

# Regression: default sinking_count protection must NOT overwrite a committed Index prescript
yi_sink = turn(10115,[skill(1011501,10,1,hits=2,sinkingSequence=[1,-1]),
                      skill(1011502,14,2,hits=3,tags=["PrescriptMarked"],sinkingSequence=[-1,-1,-1])],
               [buff("IndexPrescriptYi_0")],[buff("IndexPrescriptTargetToEnemy"),buff("Sinking",5,2)])
expect("sinking protection does not break prescript by default",yi_sink,"id.index_prescript",1011502,
       rules={"id.index_prescript":1,"team.sinking_count":1})

# Regression: phantom zero-filled enemyPlannedSkill must fall back to availableSkills[0]
phantom = turn(10000,[skill(1000001,10,1,hits=1),skill(1000004,10,kind="Guard",canDuel=False)])
phantom["enemySlots"][0]["availableSkills"] = [skill(900099,40,3,hits=3)]
phantom["enemySlots"][0]["enemyPlannedSkill"] = dict(id=0,basePower=0,coins=[],defType="Attack",canDuel=True,usable=True)
a = run(phantom)["actions"][0]
check("phantom zero planned skill falls back to real enemy skill",a["win"]<0.5,a)

# Regression: tremor_no_empty_burst only bans skills tagged TremorBurst, not ordinary S3
tremor = turn(10000,[skill(1000001,6,1),skill(1000003,30,3)])
a = run(tremor,rules={"team.tremor_no_empty_burst":1})["actions"][0]
check("ordinary S3 not banned by tremor_no_empty_burst",a["skill"]==1000003,a)
tremor["mySlots"][0]["availableSkills"][1]["tags"] = ["TremorBurst"]
a = run(tremor,rules={"team.tremor_no_empty_burst":1})["actions"][0]
check("tagged TremorBurst S3 banned when foe lacks Vibration",a["skill"]==1000001,a)

# Regression: Middle Finger counter-to-S3 activates when envyAbsoluteResonanceTotal >= 6
middle = turn(10306,[skill(1030601,10,1,sinAffinity="ENVY"),skill(1030604,4,kind="Counter",sinAffinity="ENVY")])
check("Middle stays attack below 6 envy resonance",run(middle,rules={"gen.defense_s3":1})["actions"][0]["skill"]==1030601)
middle["envyAbsoluteResonanceTotal"] = 6
expect("Middle converts counter at 6 envy resonance",middle,"gen.defense_s3",1030604,rules={"gen.defense_s3":1})

# Regression: when BOTH attack skills in a slot are disadvantaged (< 0.40), switch to Evade (1011504)
tough = turn(10115,[skill(1011503,4,3,hits=4,tags=["PrescriptMarked"]),skill(1011501,3,1,hits=2),skill(1011504,4,kind="Evade")],
             [buff("IndexPrescriptYi_1"),buff("UnlockBuffAlly_1")],[buff("IndexPrescriptTargetToEnemy")])
tough["enemySlots"][0]["enemyPlannedSkill"] = skill(114501,30,3,hits=3)
tough["enemySlots"].append(dict(tough["enemySlots"][0],slotId=21,currentTargetSlotIds=[11]))
tough["mySlots"].append(dict(tough["mySlots"][0],slotId=11,
    availableSkills=[skill(1011502,4,2,hits=3),skill(1011501,3,1,hits=2,tags=["PrescriptMarked"]),skill(1011504,4,kind="Evade")]))
actions = run(tough)["actions"]
check("all-disadvantage slot 10 switches to Evade",actions[0]["skill"]==1011504 and actions[0]["target"]==20,actions)
check("all-disadvantage slot 11 switches to Evade on uncovered slot 21",actions[1]["skill"]==1011504 and actions[1]["target"]==21,actions)

# Regression: slower Index slot avoids enemy slot aimed at a faster Native ally so it gets a real clash
collide = turn(10115,[skill(1011502,4,2,hits=3,tags=["PrescriptMarked"])],
               [buff("IndexPrescriptYi_2"),buff("UnlockBuffAlly_2"),buff("StackYisangSpecialSkill",3)],
               [buff("IndexPrescriptTargetToEnemy")])
collide["mySlots"][0]["speed"] = 3
collide["units"].append(dict(instanceId=9,personalityId=10605,isAlly=True,buffs=[],sp=10,hp=100,maxHp=100))
collide["mySlots"].insert(0,dict(slotId=9,ownerInstanceId=9,ownerPersonalityId=10605,speed=5,availableSkills=[skill(1060503,8,3,hits=2)]))
collide["enemySlots"][0]["speed"] = 2
collide["enemySlots"][0]["currentTargetSlotIds"] = [9]
collide["enemySlots"].append(dict(collide["enemySlots"][0],slotId=21,currentTargetSlotIds=[10]))
actions = run(collide,rules={"id.index_prescript":1,"core.clash_first":0,"core.steal":0,"core.guard_gate":0})["actions"]
check("slower Yi avoids faster Native ally's enemy slot 20 and clashes slot 21",actions[1]["target"]==21,actions)

# Regression: Yi_2 stacking prefers marked S1 over unmarked S2 (same 2 Hermes stacks, marked guaranteed on use)
yi2_mark = turn(10115,[skill(1011502,4,2,hits=3),skill(1011501,3,1,hits=2,tags=["PrescriptMarked"])],
                [buff("IndexPrescriptYi_2"),buff("UnlockBuffAlly_2"),buff("StackYisangSpecialSkill",3)],
                [buff("IndexPrescriptTargetToEnemy")])
expect("Yi_2 prefers marked S1 over unmarked S2",yi2_mark,"id.index_prescript",1011501)

# Regression: clash-first, prescript yields when marked skill loses clash badly but unmarked skill wins it
yield_skill = turn(10115,[skill(1011501,2,1,hits=1,tags=["PrescriptMarked"]),skill(1011502,16,2,hits=3)],
                   [buff("IndexPrescriptYi_1"),buff("UnlockBuffAlly_1")],[buff("IndexPrescriptTargetToEnemy")])
yield_skill["enemySlots"][0]["enemyPlannedSkill"] = skill(900001,12,2,hits=2)
a = run(yield_skill)["actions"][0]
check("prescript yields to winning clash skill on conflict",a["skill"]==1011502 and a["win"]>=0.5,a)

# Regression: clash-first, prescript target yields when an unclashed enemy attack needs to be clashed
yield_tgt = turn(10115,[skill(1011502,12,2,hits=2,tags=["PrescriptMarked"])],
                 [buff("IndexPrescriptYi_0")],[])
yield_tgt["units"].append(dict(yield_tgt["units"][1],instanceId=3,buffs=[buff("IndexPrescriptTargetToEnemy")]))
yield_tgt["enemySlots"].append(dict(slotId=21,ownerInstanceId=3,speed=8,currentTargetSlotIds=[],
                                    enemyPlannedSkill=skill(900002,3)))
a = run(yield_tgt)["actions"][0]
check("prescript target yields to cover unclashed enemy attack on slot 20",a["target"]==20,a)

# Regression: favored (优势) marked skill keeps prescript priority over unmarked dominating skill
fav_keep = turn(10115,[skill(1011501,10,1,hits=2,tags=["PrescriptMarked"]),skill(1011503,30,3,hits=4)],
                [buff("IndexPrescriptYi_2"),buff("UnlockBuffAlly_2"),buff("StackYisangSpecialSkill",3)],
                [buff("IndexPrescriptTargetToEnemy")])
fav_keep["enemySlots"][0]["enemyPlannedSkill"] = skill(900001,10,2,hits=2)
expect("favored marked skill keeps prescript priority over unmarked S3",fav_keep,"id.index_prescript",1011501)

# Regression: when marked boss clash is hopeless, prefer favored marked clash on another enemy over unmarked skill
fav_alt = turn(10115,[skill(1011501,12,1,hits=2,tags=["PrescriptMarked"]),skill(1011502,25,2,hits=3)],
               [buff("IndexPrescriptYi_1"),buff("UnlockBuffAlly_1")],[])
fav_alt["enemySlots"][0]["enemyPlannedSkill"] = skill(900001,6,1,hits=1)
fav_alt["units"].append(dict(fav_alt["units"][1],instanceId=3,buffs=[buff("IndexPrescriptTargetToEnemy")]))
fav_alt["enemySlots"].append(dict(slotId=21,ownerInstanceId=3,speed=3,currentTargetSlotIds=[10],
                                  enemyPlannedSkill=skill(900002,35,3,hits=3)))
a = expect("switches to favored marked clash on slot 20 instead of abandoning prescript",fav_alt,"id.index_prescript",1011501)
check("favored marked fallback targets winnable slot 20",a["target"]==20,a)

# Regression: Thumb Meursault R1 reload works independently even when id.defense_setup=0
meur = turn(10512,[skill(1051201,10,1),skill(1051202,14,2),skill(1051204,4,kind="Counter")],
            [buff("BulletPropellantAlly")])
meur["round"] = 1
expect("Thumb Meursault R1 reload without id.defense_setup",meur,"id.meursault_10512",1051204,
       rules={"id.meursault_10512":1,"id.defense_setup":0})

# Regression: auto_press_p priority syncs %LOCALAPPDATA%\SmartP\auto-press.flag
with tempfile.TemporaryDirectory() as profile:
    flag = Path(profile, "SmartP", "auto-press.flag")
    Path(profile, "toggles.ini").write_text("[general]\nmaster=1\n[priorities]\nauto_press_p=1\n[rules]\n", encoding="utf-8")
    subprocess.run([str(EXE), "--plugin"], input="STOP\n", capture_output=True, text=True, encoding="utf-8",
                   timeout=8, env={**os.environ, "SMARTP_PLUGIN_DATA": profile, "LOCALAPPDATA": profile}, check=True)
    check("auto_press_p=1 creates auto-press.flag", flag.exists())
    Path(profile, "toggles.ini").write_text("[general]\nmaster=1\n[priorities]\nauto_press_p=0\n[rules]\n", encoding="utf-8")
    subprocess.run([str(EXE), "--plugin"], input="STOP\n", capture_output=True, text=True, encoding="utf-8",
                   timeout=8, env={**os.environ, "SMARTP_PLUGIN_DATA": profile, "LOCALAPPDATA": profile}, check=True)
    check("auto_press_p=0 removes auto-press.flag", not flag.exists())

print(f"{passed} decision checks passed")
