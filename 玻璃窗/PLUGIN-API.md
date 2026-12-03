# 玻璃窗插件接口 v1

插件包是单独目录，包含根清单 `plugin.json` 及同目录的入口 EXE。清单示例见 `plugin/plugin.json`。id 使用小写 ASCII，api 为 1；name、version、entry 和 capabilities 必填。description 是管理器中的说明。entry 是同目录下的 .exe 文件名，支持中文、字母、数字、下划线、连字符和点。

## 进程生命周期

启用时以插件目录为工作目录启动入口，参数为 `--plugin`。环境变量 `SMARTP_PLUGIN_DATA` 指向该插件专用的持久化目录。准备完成后，插件向 stdout 写一行 `READY<TAB>1` 并立即刷新。主机等待握手至多 5 秒。停用或关闭主机时，主机发送一行 `STOP` 并关闭 stdin，插件应释放自己的窗口、热键及其他资源后退出。stdin 到达 EOF 同样表示退出。超时进程会由管理器结束。

命令和响应为 UTF-8 单行文本，字段用实际的制表符分隔，首条输入可带 UTF-8 BOM。插件必须逐条回应并刷新 stdout，常规日志可写入 stderr。插件菜单的「退出整个软件」向 stderr 发送独立一行 `HOST_EXIT`。

| 能力 | 主机命令 | 插件响应 |
| --- | --- | --- |
| settings | SETTINGS | 打开自己的设置窗，返回 OK |
| turn | TURN、win 或 damage、单行快照 JSON | 记录一个选招请求，返回 OK |
| decision | 同上 | PLAN、单行方案 JSON，或 NATIVE 表示沿用原版 |
| 生命周期 | IDLE | 清除当前战斗显示，返回 OK |

快照为 `include/smartp/snapshot.h` 的格式，方案编码见 `bridge/plan_wire.h`。具备 decision 的插件已收到完整快照，即便同时声明 turn，每个事件也只传递一次。多个观察插件可独立订阅；它们按接收顺序处理事件。观察插件的队列积压超过 128 条或持续无响应时停止该插件，避免阻塞选招。仅一个选招插件能同时启用。管理器不让观察插件的输出决定出招。

进程间游戏数据入口为消息模式命名管道 `SmartP.Loader.v1.<Windows 会话 ID>`，仅授权当前 Windows 用户。每次连接一个请求和一个响应，消息上限 4 MiB。适配层校验回合、槽位映射、技能、守备类型和敌方目标。相同用户会话可使用 `PING` 检查服务。`qa/Observer.cs` 是独立统计订阅的最小示例。

## 智能 P 2.1 的可选回合字段

| 数据 | 约定 |
| --- | --- |
| 技能候选 | 沿用 `availableSkills` 索引。提供方须核实当回合资源和技能形态，用 `usable` 表示可用性。觉醒 E.G.O 标记 `EgoAwakening`，侵蚀标记 `EgoCorrosion`。 |
| 指令 | 技能的 `tags` 含 `PrescriptMarked` 或 `IndexPrescriptTargetMarkToEnemy` 时表示这张技能有印记。`IndexPrescriptTargetToEnemy` 是敌方单位或部位的状态。 |
| 特定条件 | 自身 `keywords` 中的 `HanafudaMatchedLastTurn` 表示上回合已对色，`IndexEvadeConsumed` 与 `FullReloadConsumed` 表示对应的每战机会已消耗。技能标签 `SupportDefenseReady` 可确认援护机会。 |
| 集中战 | 敌槽的 `partInstanceId` 指向该部位对应的 `UnitView`，识别码支持十进制字符串。未提供时使用原槽位单位。 |
| 层数事件 | 技能的 `ruptureSequence` 和 `sinkingSequence` 是按执行顺序排列的整数数组。每次命中写入 -1，增加层数写入正数。`[-1,-1,3]` 会先打掉两层，随后加三层。没有序列时按硬币数和本地技能表中各同步档共有的无条件效果估算。 |
| 守备空指 | 方案使用守备索引并返回 `target=-1`。提供方需应用无目标守备。核对反击是否耗层时仍需提供来袭意图。 |
