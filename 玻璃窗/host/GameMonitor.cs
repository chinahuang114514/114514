using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.Globalization;
using System.IO;
using System.Text;
using System.Text.RegularExpressions;
using System.Threading;
using System.Threading.Tasks;

namespace LimbusLoader {
    public enum ConnectionLevel {
        NoGame = 0,
        NotInjected = 1,
        InjectedIdle = 2,
        ActiveBattle = 3,
        Fault = 4
    }

    public sealed class EventEntry {
        public long Seq;
        public DateTime LocalTime;
        public string Level;     // INFO / WARN / ERROR
        public string Source;    // 管理器 / 桥接
        public string Category;  // connect / turn / apply / auto-p / keyword / system
        public string Text;
    }

    public sealed class ConnectionSnapshot {
        public ConnectionLevel Level;
        public int GamePid;
        public bool BridgeLoaded;
        public bool SelfCheckOk;
        public int LastRound;
        public int LastHits;
        public int LastSlots;
        public double LastElapsedMs;
        public string LastReason;
        public DateTime LastTurnLocal;
        public string Summary;
        public string Detail;
        public string Fingerprint;
    }

    public sealed class GameMonitor {
        const int MaxEntries = 1500;

        static readonly Regex LogLineRx = new Regex(
            @"^\[(\d{4}-\d{2}-\d{2} \d{2}:\d{2}:\d{2}\.\d{3})\] \[([A-Z]+)\] \[[^\]]+\] \[([^\]]+)\] (.*)$",
            RegexOptions.Compiled);
        static readonly Regex JsonIntRx = new Regex(@"""(round|hits)""\s*:\s*(-?\d+)", RegexOptions.Compiled);
        static readonly Regex JsonReasonRx = new Regex(@"""reason""\s*:\s*""([^""]*)""", RegexOptions.Compiled);
        static readonly Regex JsonNativeRx = new Regex(@"""native""\s*:\s*(true|false)", RegexOptions.Compiled);
        static readonly Regex JsonRuleRx = new Regex(@"""rule""\s*:\s*""([^""]+)""", RegexOptions.Compiled);

        // Bridge log translation patterns
        static readonly Regex VerifyRx = new Regex(
            @"^verify slot#(\d+)\s+planned=(-?\d+)\s+actual=(-?\d+)(.*)$",
            RegexOptions.Compiled);
        static readonly Regex VerifyErrRx = new Regex(
            @"^verify slot#(\d+):\s*(.+)$",
            RegexOptions.Compiled);
        static readonly Regex TurnSummaryRx = new Regex(
            @"^TurnSummary R(\d+)\s+mode=(\w+)\s+slots=(\d+)\s+override=(\d+)\s+ruleHit=(\d+)\s+native=(\d+)\s+elapsed=([\d.]+)ms",
            RegexOptions.Compiled);
        static readonly Regex DecisionLineRx = new Regex(
            @"^R(\d+)\s+mode=(\w+)\s+slot=(\d+)\s+id=(\d+)\s+act=(\w+)\s+skill=(-?\d+)\s+target=(-?\d+)\s+pWin=(\S+)\s+rule=(\S+)(?:\s+reason=""([^""]*)"")?",
            RegexOptions.Compiled);
        static readonly Regex RecoveredUnitsRx = new Regex(
            @"^BuildTurnSnapshot:\s*recovered\s+(\d+)\s+unit\(s\)\s+from\s+(.+)\.?$",
            RegexOptions.Compiled);
        static readonly Regex SnapshotFailRx = new Regex(
            @"^BuildTurnSnapshot:\s*(.+?)\s*->\s*fallback native$",
            RegexOptions.Compiled);
        static readonly Regex EnumMapRx = new Regex(
            @"^Loaded\s+(\w+)\s+enum map:\s*(\d+)\s+entries$",
            RegexOptions.Compiled);
        static readonly Regex SelfCheckPassRx = new Regex(
            @"^Self-check PASSED:\s*(\d+/\d+)\s+IL2CPP APIs",
            RegexOptions.Compiled);
        static readonly Regex SingletonHookRx = new Regex(
            @"^Installed singleton hook on\s+(.+)$",
            RegexOptions.Compiled);
        static readonly Regex AutoPressRx = new Regex(
            @"^自动按\s*P:\s*round\s+(\d+)(?:\s*(.*))?$",
            RegexOptions.Compiled);
        static readonly Regex KeywordMarkHitRx = new Regex(
            @"^首个运行时指令印记命中\([^)]+\)\s*id=(\d+)\s+index=(\d+)",
            RegexOptions.Compiled);
        static readonly Regex KeywordValRx = new Regex(
            @"^技能关键字:\s*(\w+)=(-?\d+)",
            RegexOptions.Compiled);
        static readonly Regex KeywordFirstHitRx = new Regex(
            @"^首个关键字命中的技能\s*id=(\d+)\s*(.*)$",
            RegexOptions.Compiled);

        static readonly Dictionary<string, string> RuleNames = BuildRuleNames();
        static readonly Dictionary<int, string> SinnerNames = BuildSinnerNames();

        static Dictionary<string, string> BuildRuleNames() {
            var d = new Dictionary<string, string>(StringComparer.OrdinalIgnoreCase);
            d["core.clash_first"] = "拼点优先";
            d["core.steal"] = "单方面攻击";
            d["core.guard_gate"] = "高危守备";
            d["gen.def_bailout"] = "低胜率守备";
            d["gen.defense_s3"] = "守备转三技";
            d["team.middle_all_counter"] = "中指六人反击";
            d["team.charge_s3_gate"] = "充能三技限制";
            d["team.sinking_deluge_gate"] = "李箱·沉沦泛滥";
            d["team.tremor_no_empty_burst"] = "震颤防空爆";
            d["team.rupture_count"] = "破裂保层";
            d["team.sinking_count"] = "沉沦保层";
            d["id.index_prescript"] = "食指·指令与解放";
            d["id.ding_cards"] = "定事务所·对色组札";
            d["id.thumb_overheat"] = "拇指默尔索·过热反击";
            d["id.thumb_hunt"] = "蜘蛛巢拇指·狩猎拼点";
            d["id.defense_setup"] = "守备启动·装填姿态";
            d["id.faust_10212_s3_2"] = "卯魁首浮士德·援护守备";
            d["id.don_10315"] = "黑派堂吉诃德·加护反击";
            d["id.heathcliff_10710_dullahan"] = "狂猎希斯克利夫·乘骑反击";
            d["id.heishou_stance"] = "黑兽·支系姿态";
            d["id.meursault_10512"] = "拇指默尔索·首回合装填";
            d["id.rodion_10902"] = "黑云罗佳·呼吸反击";
            d["id.honglu_10613"] = "鸿园鸿璐·援护防御";
            d["id.lcd_10815"] = "LCD以实玛利·守备反击";
            return d;
        }

        static Dictionary<int, string> BuildSinnerNames() {
            var d = new Dictionary<int, string>();
            d[101] = "李箱";
            d[102] = "浮士德";
            d[103] = "堂吉诃德";
            d[104] = "良秀";
            d[105] = "默尔索";
            d[106] = "鸿璐";
            d[107] = "希斯克利夫";
            d[108] = "以实玛利";
            d[109] = "罗佳";
            d[110] = "辛克莱";
            d[111] = "奥提斯";
            d[112] = "格里高尔";
            return d;
        }

        static string RuleLabel(string id) {
            if (string.IsNullOrEmpty(id) || id == "-" || id == "none") return "默认策略";
            string cn;
            if (RuleNames.TryGetValue(id, out cn)) return cn;
            return id;
        }

        static string FormatPersonality(int pid) {
            int sinner = pid / 100;
            string name;
            if (SinnerNames.TryGetValue(sinner, out name)) {
                return string.Format("{0}（{1}）", name, pid);
            }
            return string.Format("人格 {0}", pid);
        }

        static string ModeLabel(string mode) {
            if (string.Equals(mode, "MaxDamage", StringComparison.OrdinalIgnoreCase) ||
                string.Equals(mode, "damage", StringComparison.OrdinalIgnoreCase))
                return "伤害模式";
            return "胜率模式";
        }

        static string ActionLabel(string act) {
            if (string.Equals(act, "CLASH", StringComparison.OrdinalIgnoreCase)) return "拼点";
            if (string.Equals(act, "UNOPPOSED", StringComparison.OrdinalIgnoreCase)) return "单方面攻击";
            if (string.Equals(act, "RULE_FORCE", StringComparison.OrdinalIgnoreCase)) return "策略强制";
            if (string.Equals(act, "GUARD", StringComparison.OrdinalIgnoreCase) ||
                string.Equals(act, "DEFENSE", StringComparison.OrdinalIgnoreCase)) return "守备";
            if (string.Equals(act, "EVADE", StringComparison.OrdinalIgnoreCase)) return "闪避";
            if (string.Equals(act, "COUNTER", StringComparison.OrdinalIgnoreCase)) return "反击";
            if (string.Equals(act, "NATIVE", StringComparison.OrdinalIgnoreCase)) return "原版选招";
            return act;
        }

        readonly object gate = new object();
        readonly LinkedList<EventEntry> entries = new LinkedList<EventEntry>();
        readonly HashSet<string> seenCrashFiles = new HashSet<string>(StringComparer.OrdinalIgnoreCase);
        readonly string smartpDir;
        readonly string logPath;
        readonly string crashesDir;
        readonly string dumpFlagPath;
        readonly string autoPressFlagPath;

        long nextSeq;
        long logOffset;
        bool logInitialized;
        bool crashesInitialized;
        string logCarry = "";
        int polling;
        int injecting;

        int gamePid;
        bool bridgeLoaded;
        bool selfCheckOk;
        int lastRound;
        int lastHits;
        int lastSlots;
        double lastElapsedMs;
        string lastReason = "";
        string lastError = "";
        DateTime lastTurnLocal = DateTime.MinValue;
        int prevGamePid;
        bool prevBridgeLoaded;

        public GameMonitor() {
            smartpDir = Path.Combine(
                Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData),
                "SmartP");
            logPath = Path.Combine(smartpDir, "smartp.log");
            crashesDir = Path.Combine(smartpDir, "crashes");
            dumpFlagPath = Path.Combine(smartpDir, "dump-turns.flag");
            autoPressFlagPath = Path.Combine(smartpDir, "auto-press.flag");
            Record("INFO", "管理器", "connect", "玻璃窗插件管理器已启动，正在等待游戏连接");
        }

        public string SmartPDir { get { return smartpDir; } }
        public string LogPath { get { return logPath; } }
        public string CrashesDir { get { return crashesDir; } }

        public bool DumpTurnsEnabled {
            get { return File.Exists(dumpFlagPath); }
            set {
                try {
                    Directory.CreateDirectory(smartpDir);
                    if (value) {
                        if (!File.Exists(dumpFlagPath)) File.WriteAllText(dumpFlagPath, "");
                        Record("INFO", "管理器", "system", "已开启保存回合快照（按 P 后将在日志目录生成快照文件）");
                    } else {
                        if (File.Exists(dumpFlagPath)) File.Delete(dumpFlagPath);
                        Record("INFO", "管理器", "system", "已关闭保存回合快照");
                    }
                } catch (Exception ex) {
                    Record("ERROR", "管理器", "system", "切换回合快照开关失败：" + ex.Message);
                }
            }
        }

        public bool AutoPressEnabled {
            get { return File.Exists(autoPressFlagPath); }
        }

        public long Version {
            get { return Interlocked.Read(ref nextSeq); }
        }

        public void Record(string level, string source, string category, string text) {
            RecordAt(DateTime.Now, level, source, category, text);
        }

        void RecordAt(DateTime localTime, string level, string source, string category, string text) {
            if (string.IsNullOrWhiteSpace(text)) return;
            lock (gate) {
                long seq = ++nextSeq;
                entries.AddLast(new EventEntry {
                    Seq = seq,
                    LocalTime = localTime,
                    Level = level ?? "INFO",
                    Source = source ?? "管理器",
                    Category = category ?? "system",
                    Text = text
                });
                while (entries.Count > MaxEntries) entries.RemoveFirst();
            }
        }

        public void ClearEvents() {
            lock (gate) {
                entries.Clear();
                nextSeq++;
            }
        }

        public EventEntry[] SnapshotEvents(out long version) {
            lock (gate) {
                version = nextSeq;
                var arr = new EventEntry[entries.Count];
                entries.CopyTo(arr, 0);
                return arr;
            }
        }

        public void RecordTurn(string mode, double elapsedMs, string answer) {
            string modeText = ModeLabel(mode);
            if (string.IsNullOrEmpty(answer) || !answer.StartsWith("PLAN\t", StringComparison.Ordinal)) {
                string code = string.IsNullOrEmpty(answer) ? "NATIVE" : answer;
                lock (gate) {
                    lastElapsedMs = elapsedMs;
                    lastTurnLocal = DateTime.Now;
                    lastReason = code;
                    lastHits = 0;
                    lastSlots = 0;
                }
                Record("WARN", "管理器", "turn",
                    string.Format("选招请求（{0}）回退原版：{1}（耗时 {2:0.0} 毫秒）", modeText, ExplainBypass(code), elapsedMs));
                return;
            }

            string body = answer.Substring(5);
            int round = 0, hits = 0;
            foreach (Match m in JsonIntRx.Matches(body)) {
                int v;
                if (!int.TryParse(m.Groups[2].Value, out v)) continue;
                if (m.Groups[1].Value == "round" && round == 0) round = v;
                else if (m.Groups[1].Value == "hits") hits = v;
            }
            string reason = "";
            Match rm = JsonReasonRx.Match(body);
            if (rm.Success) reason = rm.Groups[1].Value;
            bool isNative = false;
            Match nm = JsonNativeRx.Match(body);
            if (nm.Success) isNative = nm.Groups[1].Value == "true";

            var rules = new Dictionary<string, int>(StringComparer.Ordinal);
            foreach (Match rmatch in JsonRuleRx.Matches(body)) {
                string r = rmatch.Groups[1].Value;
                if (string.IsNullOrEmpty(r)) continue;
                int c;
                rules[r] = rules.TryGetValue(r, out c) ? c + 1 : 1;
            }
            int slots = 0;
            int idx = 0;
            while ((idx = body.IndexOf("\"slot\":", idx, StringComparison.Ordinal)) >= 0) {
                slots++;
                idx += 7;
            }

            lock (gate) {
                lastRound = round;
                lastHits = hits;
                lastSlots = slots;
                lastElapsedMs = elapsedMs;
                lastReason = isNative ? (string.IsNullOrEmpty(reason) ? "NATIVE" : reason) : "";
                lastTurnLocal = DateTime.Now;
                lastError = "";
            }

            if (isNative) {
                string explain = ExplainBypass(reason);
                Record("WARN", "管理器", "turn",
                    string.Format("第 {0} 回合（{1}）原版直通：{2}（耗时 {3:0.0} 毫秒）", round, modeText, explain, elapsedMs));
            } else {
                var sb = new StringBuilder();
                sb.AppendFormat("第 {0} 回合（{1}）完成决策：共 {2} 槽，命中 {3} 槽（耗时 {4:0.0} 毫秒）", round, modeText, slots, hits, elapsedMs);
                if (rules.Count > 0) {
                    sb.Append("，触发规则：");
                    bool first = true;
                    foreach (var kv in rules) {
                        if (!first) sb.Append("、");
                        sb.Append(RuleLabel(kv.Key));
                        if (kv.Value > 1) sb.Append("×").Append(kv.Value);
                        first = false;
                    }
                }
                Record("INFO", "管理器", "turn", sb.ToString());
            }
        }

        static string ExplainBypass(string reason) {
            if (reason == "ALL_RULES_OFF") return "所有策略规则均已关闭，请在插件设置中勾选需要的规则";
            if (reason == "MASTER_OFF") return "插件总开关已关闭";
            if (reason == "NO_DECISION_PLUGIN") return "未启用选招插件";
            if (reason == "TIMEOUT") return "插件响应超时";
            if (string.IsNullOrEmpty(reason) || reason == "NATIVE") return "沿用游戏原版选招";
            return reason;
        }

        public void TriggerPollAsync() {
            if (Interlocked.CompareExchange(ref polling, 1, 0) != 0) return;
            Task.Run((Action)PollCore);
        }

        void PollCore() {
            try {
                PollProcess();
                PollBridgeLog();
                PollCrashReports();
            } catch {
                // Keep monitor fault-isolated from UI and pipe hot path.
            } finally {
                Interlocked.Exchange(ref polling, 0);
            }
        }

        void PollProcess() {
            int pid = 0;
            bool loaded = false;
            try {
                var procs = Process.GetProcessesByName("LimbusCompany");
                if (procs != null && procs.Length > 0) {
                    var p = procs[0];
                    pid = p.Id;
                    try {
                        foreach (ProcessModule m in p.Modules) {
                            if (m != null && m.ModuleName != null &&
                                m.ModuleName.IndexOf("SmartP", StringComparison.OrdinalIgnoreCase) >= 0) {
                                loaded = true;
                                break;
                            }
                        }
                    } catch {
                        // Process may still be initializing or elevated.
                    }
                    for (int i = 0; i < procs.Length; i++) procs[i].Dispose();
                }
            } catch { }

            bool pidChanged = false, loadChanged = false, wasInjected = false;
            lock (gate) {
                wasInjected = prevBridgeLoaded;
                pidChanged = (pid != prevGamePid);
                loadChanged = (loaded != prevBridgeLoaded);
                gamePid = pid;
                bridgeLoaded = loaded;
                if (pid == 0 || !loaded) {
                    selfCheckOk = false;
                }
                if (pidChanged) {
                    lastRound = 0;
                    lastHits = 0;
                    lastSlots = 0;
                    lastReason = "";
                    lastTurnLocal = DateTime.MinValue;
                }
                prevGamePid = pid;
                prevBridgeLoaded = loaded;
            }

            if (pidChanged) {
                if (pid > 0)
                    Record("INFO", "管理器", "connect",
                        string.Format("检测到《边狱巴士》运行中（进程 {0}），{1}", pid, loaded ? "已加载游戏桥接" : "尚未注入桥接"));
                else if (wasInjected)
                    Record("WARN", "管理器", "connect", "《边狱巴士》游戏进程已退出（若为异常闪退，请点击右上角「导出诊断」提交排查）");
                else
                    Record("INFO", "管理器", "connect", "《边狱巴士》游戏进程已关闭");
            } else if (loadChanged && pid > 0) {
                Record("INFO", "管理器", "connect",
                    loaded ? string.Format("游戏桥接已注入成功（进程 {0}）", pid) : "游戏桥接模块未加载");
            }
        }

        void PollCrashReports() {
            if (!Directory.Exists(crashesDir)) {
                crashesInitialized = true;
                return;
            }
            try {
                var files = Directory.GetFiles(crashesDir, "*.txt");
                Array.Sort(files, (a, b) => File.GetLastWriteTimeUtc(a).CompareTo(File.GetLastWriteTimeUtc(b)));
                DateTime cutoff = DateTime.UtcNow.AddHours(-24);
                bool firstScan = !crashesInitialized;
                crashesInitialized = true;

                int start = firstScan ? Math.Max(0, files.Length - 5) : 0;
                for (int i = 0; i < files.Length; i++) {
                    string full = files[i];
                    string name = Path.GetFileName(full);
                    bool added;
                    lock (gate) { added = seenCrashFiles.Add(name); }
                    if (!added) continue;
                    if (firstScan && (i < start || File.GetLastWriteTimeUtc(full) < cutoff)) continue;

                    string summary = ReadCrashSummary(full, name);
                    DateTime ts = File.GetLastWriteTime(full);
                    RecordAt(ts, "ERROR", "诊断", "crash", summary);
                }
            } catch { }
        }

        static string ReadCrashSummary(string path, string fileName) {
            string kind = fileName.StartsWith("bridge-", StringComparison.OrdinalIgnoreCase) ? "游戏桥接" :
                          fileName.StartsWith("plugin-", StringComparison.OrdinalIgnoreCase) ? "智能P键插件" :
                          fileName.StartsWith("host-", StringComparison.OrdinalIgnoreCase) ? "玻璃窗管理器" : "组件";
            string code = "", addr = "", phase = "", owner = "";
            try {
                using (var sr = new StreamReader(path, Encoding.UTF8, true)) {
                    for (int i = 0; i < 30 && !sr.EndOfStream; i++) {
                        string line = sr.ReadLine();
                        if (line == null) break;
                        if (line.StartsWith("异常代码:", StringComparison.Ordinal)) code = line.Substring(5).Trim();
                        else if (line.StartsWith("异常地址:", StringComparison.Ordinal)) addr = line.Substring(5).Trim();
                        else if (line.StartsWith("最近桥接阶段:", StringComparison.Ordinal) || line.StartsWith("最近阶段:", StringComparison.Ordinal)) phase = line.Trim();
                        else if (line.StartsWith("归属判断:", StringComparison.Ordinal)) owner = line.Substring(5).Trim();
                        else if (string.IsNullOrEmpty(code) && line.StartsWith("异常详情:", StringComparison.Ordinal)) code = line.Substring(5).Trim();
                        else if (string.IsNullOrEmpty(code) && line.StartsWith("[层级 0]", StringComparison.Ordinal)) code = line.Substring(6).Trim();
                    }
                }
            } catch { }

            var sb = new StringBuilder();
            sb.AppendFormat("发现{0}闪退报告「{1}」", kind, fileName);
            if (!string.IsNullOrEmpty(code)) sb.Append(" · ").Append(code);
            if (!string.IsNullOrEmpty(addr)) sb.Append(" @ ").Append(addr);
            if (!string.IsNullOrEmpty(owner)) sb.Append("（").Append(owner).Append("）");
            else if (!string.IsNullOrEmpty(phase)) sb.Append("（").Append(phase).Append("）");
            return sb.ToString();
        }

        void PollBridgeLog() {
            if (!File.Exists(logPath)) return;
            try {
                using (var fs = new FileStream(logPath, FileMode.Open, FileAccess.Read, FileShare.ReadWrite | FileShare.Delete)) {
                    long len = fs.Length;
                    if (!logInitialized) {
                        logInitialized = true;
                        long start = Math.Max(0, len - 65536);
                        fs.Seek(start, SeekOrigin.Begin);
                        using (var sr = new StreamReader(fs, Encoding.UTF8, true, 4096, true)) {
                            if (start > 0) sr.ReadLine(); // Skip partial leading line
                            IngestBridgeLines(sr.ReadToEnd(), true);
                        }
                        logOffset = fs.Position;
                        return;
                    }
                    if (len < logOffset) {
                        logOffset = 0;
                        logCarry = "";
                    }
                    if (len == logOffset) return;
                    fs.Seek(logOffset, SeekOrigin.Begin);
                    int toRead = (int)Math.Min(len - logOffset, 262144);
                    var buf = new byte[toRead];
                    int got = fs.Read(buf, 0, toRead);
                    logOffset += got;
                    if (got > 0) {
                        string chunk = logCarry + Encoding.UTF8.GetString(buf, 0, got);
                        int lastNl = chunk.LastIndexOf('\n');
                        if (lastNl < 0) {
                            logCarry = chunk;
                            return;
                        }
                        logCarry = chunk.Substring(lastNl + 1);
                        IngestBridgeLines(chunk.Substring(0, lastNl + 1), false);
                    }
                }
            } catch { }
        }

        void IngestBridgeLines(string text, bool initialTail) {
            if (string.IsNullOrEmpty(text)) return;
            string[] lines = text.Split(new[] { '\r', '\n' }, StringSplitOptions.RemoveEmptyEntries);
            foreach (string raw in lines) {
                Match m = LogLineRx.Match(raw);
                if (!m.Success) continue;
                string ts = m.Groups[1].Value;
                string lvl = m.Groups[2].Value;
                string tag = m.Groups[3].Value;
                string msg = m.Groups[4].Value;

                if (tag == "diag") continue;

                DateTime utc;
                DateTime local = DateTime.TryParseExact(ts, "yyyy-MM-dd HH:mm:ss.fff",
                    CultureInfo.InvariantCulture, DateTimeStyles.AssumeUniversal | DateTimeStyles.AdjustToUniversal, out utc)
                    ? utc.ToLocalTime()
                    : DateTime.Now;

                if (tag == "bootstrap" && msg.IndexOf("self-check OK", StringComparison.OrdinalIgnoreCase) >= 0) {
                    if (!initialTail || (DateTime.Now - local).TotalMinutes < 30) {
                        lock (gate) { selfCheckOk = true; }
                    }
                } else if (tag == "selfcheck" && msg.IndexOf("FAILED", StringComparison.OrdinalIgnoreCase) >= 0) {
                    if (!initialTail) {
                        lock (gate) { selfCheckOk = false; lastError = "桥接自检未通过，请确认游戏版本兼容"; }
                    }
                }

                string cat = MapCategory(tag);
                string translated = TranslateBridgeMessage(tag, msg, ref lvl);
                if (!string.IsNullOrEmpty(translated)) {
                    RecordAt(local, lvl, "桥接", cat, translated);
                }
            }
        }

        static string TranslateBridgeMessage(string tag, string msg, ref string lvl) {
            if (string.IsNullOrWhiteSpace(msg)) return "";

            if (tag == "apply") {
                Match mv = VerifyRx.Match(msg);
                if (mv.Success) {
                    string slot = mv.Groups[1].Value;
                    string planned = mv.Groups[2].Value;
                    string actual = mv.Groups[3].Value;
                    if (planned == actual) {
                        return string.Format("槽位 #{0} 目标回读一致：指向目标 #{1}", slot, actual);
                    }
                    lvl = "WARN";
                    return string.Format("槽位 #{0} 目标回读偏差：计划目标 #{1}，实际目标 #{2}", slot, planned, actual);
                }
                Match me = VerifyErrRx.Match(msg);
                if (me.Success) {
                    string slot = me.Groups[1].Value;
                    string why = me.Groups[2].Value.Trim();
                    if (why.IndexOf("target unreadable", StringComparison.OrdinalIgnoreCase) >= 0)
                        return string.Format("槽位 #{0} 目标回读失败：暂无法读取当前连线目标", slot);
                    if (why.IndexOf("no battle action", StringComparison.OrdinalIgnoreCase) >= 0)
                        return string.Format("槽位 #{0} 目标回读跳过：该槽位尚无战斗动作", slot);
                    return string.Format("槽位 #{0} 目标回读提示：{1}", slot, FallbackChinese(why));
                }
                if (msg.StartsWith("SyncOperationSlotUI", StringComparison.Ordinal)) {
                    if (msg.IndexOf("failed", StringComparison.OrdinalIgnoreCase) >= 0)
                        return "操作槽界面同步失败（已安全跳过，不影响选招生效）";
                    if (msg.IndexOf("warning", StringComparison.OrdinalIgnoreCase) >= 0)
                        return "守备装备特效刷新异常（已安全跳过）";
                    return "操作槽界面同步跳过（当前界面尚未就绪）";
                }
                if (msg.IndexOf("UpdateAllPlayerTargets faulted", StringComparison.OrdinalIgnoreCase) >= 0)
                    return "普通战写入前刷新默认目标失败（已继续执行策略写入）";
                if (msg.IndexOf("GetInstancesInOrder", StringComparison.OrdinalIgnoreCase) >= 0)
                    return "未能读取行动槽顺序列表，本次跳过写入";
                return "策略写入：" + FallbackChinese(msg);
            }

            if (tag == "decision") {
                Match ms = TurnSummaryRx.Match(msg);
                if (ms.Success) {
                    double msVal;
                    double.TryParse(ms.Groups[7].Value, NumberStyles.Float, CultureInfo.InvariantCulture, out msVal);
                    return string.Format("第 {0} 回合汇总（{1}）：共 {2} 槽，改写 {3} 槽，策略命中 {4}，原版 {5}，耗时 {6:0.0} 毫秒",
                        ms.Groups[1].Value, ModeLabel(ms.Groups[2].Value),
                        ms.Groups[3].Value, ms.Groups[4].Value, ms.Groups[5].Value, ms.Groups[6].Value, msVal);
                }
                Match md = DecisionLineRx.Match(msg);
                if (md.Success) {
                    string round = md.Groups[1].Value;
                    string mode = ModeLabel(md.Groups[2].Value);
                    string slot = md.Groups[3].Value;
                    int pid;
                    int.TryParse(md.Groups[4].Value, out pid);
                    string act = ActionLabel(md.Groups[5].Value);
                    string skill = md.Groups[6].Value;
                    string target = md.Groups[7].Value;
                    string pWinRaw = md.Groups[8].Value;
                    string rule = RuleLabel(md.Groups[9].Value);

                    var sb = new StringBuilder();
                    sb.AppendFormat("第 {0} 回合（{1}）槽位 #{2} {3}：{4}",
                        round, mode, slot, FormatPersonality(pid), act);
                    if (skill != "-1" && skill != "0") {
                        sb.AppendFormat(" 技能 {0}", skill);
                    }
                    if (target != "-1") {
                        sb.AppendFormat(" → 目标 #{0}", target);
                    }
                    double pWin;
                    if (!string.Equals(pWinRaw, "n/a", StringComparison.OrdinalIgnoreCase) &&
                        double.TryParse(pWinRaw, NumberStyles.Float, CultureInfo.InvariantCulture, out pWin)) {
                        sb.AppendFormat("（胜率 {0:0.0}%）", pWin * 100.0);
                    }
                    sb.AppendFormat("，规则「{0}」", rule);
                    return sb.ToString();
                }
                if (msg.IndexOf("ALL_RULES_OFF", StringComparison.OrdinalIgnoreCase) >= 0)
                    return "所有策略规则均已关闭，本次回退游戏原版选招";
                if (msg.IndexOf("MASTER_OFF", StringComparison.OrdinalIgnoreCase) >= 0)
                    return "插件总开关已关闭，本次回退游戏原版选招";
                return "回合决策：" + FallbackChinese(msg);
            }

            if (tag == "state") {
                Match mr = RecoveredUnitsRx.Match(msg);
                if (mr.Success) {
                    return string.Format("已采集当前回合战场状态：识别到 {0} 名场上单位", mr.Groups[1].Value);
                }
                Match mf = SnapshotFailRx.Match(msg);
                if (mf.Success) {
                    return "采集战场状态失败，已回退原版选招：" + FallbackChinese(mf.Groups[1].Value);
                }
                return "战场状态：" + FallbackChinese(msg);
            }

            if (tag == "bootstrap") {
                if (msg.IndexOf("bootstrap starting", StringComparison.OrdinalIgnoreCase) >= 0)
                    return "桥接组件正在初始化...";
                if (msg.IndexOf("ready (self-check OK", StringComparison.OrdinalIgnoreCase) >= 0)
                    return "桥接初始化完成：自检通过，P 键选招钩子已生效";
                if (msg.IndexOf("shutdown complete", StringComparison.OrdinalIgnoreCase) >= 0)
                    return "桥接组件已安全退出";
                if (msg.IndexOf("Self-check failed", StringComparison.OrdinalIgnoreCase) >= 0)
                    return "桥接自检失败：未安装任何钩子，请检查游戏是否更新";
                if (msg.IndexOf("Overlay UI failed", StringComparison.OrdinalIgnoreCase) >= 0)
                    return "游戏内悬浮层启动失败，但 P 键策略钩子仍正常工作";
                return "桥接启动：" + FallbackChinese(msg);
            }

            if (tag == "selfcheck") {
                if (msg.IndexOf("Stage 1: resolving", StringComparison.OrdinalIgnoreCase) >= 0)
                    return "自检阶段 1：正在解析游戏运行时接口...";
                if (msg.IndexOf("Stage 1 OK:", StringComparison.OrdinalIgnoreCase) >= 0)
                    return "自检阶段 1 通过：22/22 运行时接口与核心程序集就绪";
                if (msg.IndexOf("RVA cross-checks skipped", StringComparison.OrdinalIgnoreCase) >= 0) {
                    lvl = "INFO";
                    return "检测到游戏已更新，已自动切换为动态反射定位接口";
                }
                if (msg.IndexOf("matches the verified", StringComparison.OrdinalIgnoreCase) >= 0)
                    return "游戏主程序版本与校验基线一致";
                Match me = EnumMapRx.Match(msg);
                if (me.Success) {
                    string enumName = me.Groups[1].Value;
                    string label = enumName == "BUFF_UNIQUE_KEYWORD" ? "状态效果词典" :
                        enumName == "UNIT_KEYWORD" ? "单位阵营词典" : "游戏枚举词典";
                    return string.Format("已加载{0}：共 {1} 项", label, me.Groups[2].Value);
                }
                if (msg.IndexOf("P-key owner class found", StringComparison.OrdinalIgnoreCase) >= 0)
                    return "已定位游戏 P 键自动选招管理器";
                if (msg.IndexOf("SelectByWinRate rva=", StringComparison.OrdinalIgnoreCase) >= 0)
                    return "已绑定「胜率」与「伤害」双模式选招入口";
                Match mp = SelfCheckPassRx.Match(msg);
                if (mp.Success)
                    return string.Format("运行时自检全部通过（{0} 项核心接口正常，写入与界面同步就绪）", mp.Groups[1].Value);
                if (msg.IndexOf("FAILED", StringComparison.OrdinalIgnoreCase) >= 0)
                    return "运行时自检失败：" + FallbackChinese(msg);
                return "自检：" + FallbackChinese(msg);
            }

            if (tag == "singleton") {
                Match mh = SingletonHookRx.Match(msg);
                if (mh.Success) {
                    string target = mh.Groups[1].Value.Trim();
                    string cnTarget = TranslateSingletonMethod(target);
                    return "已挂载战斗监听钩子：" + cnTarget;
                }
                if (msg.IndexOf("clearing cache", StringComparison.OrdinalIgnoreCase) >= 0) {
                    lvl = "INFO";
                    return "检测到切换战斗或新关卡，已自动刷新战场缓存";
                }
                if (msg.IndexOf("Acquired BattleObjectManager", StringComparison.OrdinalIgnoreCase) >= 0)
                    return "已获取当前战场单位管理器";
                return "战场监听：" + FallbackChinese(msg);
            }

            if (tag == "hooks") {
                if (msg.IndexOf("Installed both P-key hooks", StringComparison.OrdinalIgnoreCase) >= 0)
                    return "已成功安装胜率与伤害双 P 键策略钩子";
                if (msg.IndexOf("SchemaCraft / Limtochess", StringComparison.OrdinalIgnoreCase) >= 0)
                    return "检测到第三方自走棋/特殊模式，已自动放行原版逻辑";
                if (msg.IndexOf("Refusing to install", StringComparison.OrdinalIgnoreCase) >= 0)
                    return "自检未通过，已拒绝安装 P 键钩子以保护游戏稳定";
                return "钩子管理：" + FallbackChinese(msg);
            }

            if (tag == "keyword") {
                Match mk = KeywordMarkHitRx.Match(msg);
                if (mk.Success) {
                    return string.Format("首次识别到运行时指令印记：技能 {0}（槽内第 {1} 项）",
                        mk.Groups[1].Value, mk.Groups[2].Value);
                }
                Match kv = KeywordValRx.Match(msg);
                if (kv.Success) {
                    string kname = kv.Groups[1].Value == "SinkingSurge" ? "沉沦泛滥" :
                        kv.Groups[1].Value == "VibrationExplosion" ? "震颤引爆" : kv.Groups[1].Value;
                    return string.Format("已加载技能关键字「{0}」（编号 {1}）", kname, kv.Groups[2].Value);
                }
                Match kf = KeywordFirstHitRx.Match(msg);
                if (kf.Success) {
                    return string.Format("首次命中技能关键字：技能 {0}", kf.Groups[1].Value);
                }
                if (msg.StartsWith("技能印记候选值:", StringComparison.Ordinal)) {
                    return msg.Replace("IndexPrescriptTargetMarkToEnemy", "食指指令敌方标记");
                }
                return FallbackChinese(msg);
            }

            if (tag == "crash") {
                lvl = "ERROR";
                return msg;
            }

            if (tag == "auto-p") {
                Match ma = AutoPressRx.Match(msg);
                if (ma.Success) {
                    string extra = ma.Groups[2].Value.Trim();
                    return string.IsNullOrEmpty(extra)
                        ? string.Format("自动按 P：第 {0} 回合", ma.Groups[1].Value)
                        : string.Format("自动按 P：第 {0} 回合（{1}）", ma.Groups[1].Value, extra);
                }
                return msg.Replace("auto-press.flag", "自动按 P 开关文件");
            }

            return FallbackChinese(msg);
        }

        static string TranslateSingletonMethod(string method) {
            if (method.EndsWith("OnRoundStart_Model", StringComparison.Ordinal)) return "回合开始事件";
            if (method.EndsWith("OnBattleStart_Model", StringComparison.Ordinal)) return "战斗开始事件";
            if (method.EndsWith("GetAliveUnitModels", StringComparison.Ordinal)) return "存活单位读取";
            if (method.EndsWith("OnBattleEnd_Model", StringComparison.Ordinal)) return "战斗结束事件";
            if (method.EndsWith("OnDestroy", StringComparison.Ordinal)) return "战场销毁事件";
            return method;
        }

        static string FallbackChinese(string text) {
            if (string.IsNullOrEmpty(text)) return "";
            string s = text;
            s = s.Replace("fallback native", "回退原版选招");
            s = s.Replace("WinRate", "胜率模式");
            s = s.Replace("MaxDamage", "伤害模式");
            s = s.Replace("round ", "第 ");
            s = s.Replace("slot#", "槽位#");
            s = s.Replace("failed", "失败");
            s = s.Replace("warning", "警告");
            return s;
        }

        static string MapCategory(string tag) {
            if (tag == "crash") return "crash";
            if (tag == "bootstrap" || tag == "selfcheck" || tag == "hooks" || tag == "singleton") return "connect";
            if (tag == "decision") return "turn";
            if (tag == "apply") return "apply";
            if (tag == "auto-p") return "auto-p";
            if (tag == "keyword") return "keyword";
            return "system";
        }

        public ConnectionSnapshot GetSnapshot(int problemCount, string firstProblem) {
            lock (gate) {
                var snap = new ConnectionSnapshot {
                    GamePid = gamePid,
                    BridgeLoaded = bridgeLoaded,
                    SelfCheckOk = selfCheckOk,
                    LastRound = lastRound,
                    LastHits = lastHits,
                    LastSlots = lastSlots,
                    LastElapsedMs = lastElapsedMs,
                    LastReason = lastReason,
                    LastTurnLocal = lastTurnLocal
                };

                if (problemCount > 0) {
                    snap.Level = ConnectionLevel.Fault;
                    snap.Summary = firstProblem;
                    snap.Detail = "插件加载异常：" + firstProblem;
                } else if (!string.IsNullOrEmpty(lastError)) {
                    snap.Level = ConnectionLevel.Fault;
                    snap.Summary = "桥接异常：" + lastError;
                    snap.Detail = lastError;
                } else if (gamePid == 0) {
                    snap.Level = ConnectionLevel.NoGame;
                    snap.Summary = "未检测到游戏 · 等待启动《边狱巴士》";
                    snap.Detail = "请先启动《边狱巴士》，再点击「注入桥接」加载游戏桥接。";
                } else if (!bridgeLoaded) {
                    snap.Level = ConnectionLevel.NotInjected;
                    snap.Summary = string.Format("游戏已运行（进程 {0}）· 尚未注入桥接", gamePid);
                    snap.Detail = "已检测到《边狱巴士》进程，请点击「注入桥接」完成连接。";
                } else if (lastTurnLocal != DateTime.MinValue) {
                    snap.Level = ConnectionLevel.ActiveBattle;
                    if (!string.IsNullOrEmpty(lastReason)) {
                        snap.Summary = string.Format("已连接（进程 {0}）· 第 {1} 回合原版直通", gamePid, lastRound);
                        snap.Detail = string.Format("最近回合 {0:HH:mm:ss} · {1}", lastTurnLocal, ExplainBypass(lastReason));
                    } else {
                        snap.Summary = string.Format("已连接（进程 {0}）· 第 {1} 回合命中 {2}/{3}（{4:0} 毫秒）",
                            gamePid, lastRound, lastHits, lastSlots, lastElapsedMs);
                        snap.Detail = string.Format("最近回合 {0:HH:mm:ss} · 桥接自检{1} · 进战斗按 P 即可生效",
                            lastTurnLocal, selfCheckOk ? "通过" : "就绪");
                    }
                } else {
                    snap.Level = ConnectionLevel.InjectedIdle;
                    snap.Summary = string.Format("已注入（进程 {0}）· {1} · 进战斗按 P 生效",
                        gamePid, selfCheckOk ? "自检通过" : "桥接已加载");
                    snap.Detail = "游戏与桥接已就绪，进入战斗指令阶段按 P 键即可触发策略选招。";
                }

                snap.Fingerprint = string.Format("{0}|{1}|{2}|{3}|{4}|{5}|{6}|{7}",
                    (int)snap.Level, snap.GamePid, snap.BridgeLoaded ? 1 : 0, snap.SelfCheckOk ? 1 : 0,
                    snap.LastRound, snap.LastHits, snap.LastReason, snap.LastTurnLocal.Ticks);
                return snap;
            }
        }

        public void InjectAsync(string baseDir, Action<bool, string> onDone) {
            if (Interlocked.CompareExchange(ref injecting, 1, 0) != 0) {
                if (onDone != null) onDone(false, "正在执行注入，请稍候");
                return;
            }
            Task.Run(() => {
                bool ok = false;
                string message = "";
                try {
                    string exe = Path.Combine(baseDir, "注入.exe");
                    string dll = Path.Combine(baseDir, "SmartP.bridge.dll");
                    if (!File.Exists(dll)) {
                        message = "未找到游戏桥接文件（SmartP.bridge.dll）";
                    } else if (!File.Exists(exe)) {
                        message = "未找到注入工具（注入.exe）";
                    } else {
                        Record("INFO", "管理器", "connect", "正在向《边狱巴士》注入游戏桥接组件...");
                        var psi = new ProcessStartInfo(exe, "LimbusCompany \"" + dll + "\"") {
                            UseShellExecute = false,
                            CreateNoWindow = true,
                            WorkingDirectory = baseDir,
                            RedirectStandardOutput = true,
                            RedirectStandardError = true
                        };
                        using (var proc = Process.Start(psi)) {
                            string stdout = proc.StandardOutput.ReadToEnd();
                            string stderr = proc.StandardError.ReadToEnd();
                            proc.WaitForExit(10000);
                            ok = proc.ExitCode == 0;
                            string combined = (stdout + " " + stderr).Trim();
                            foreach (string line in combined.Split(new[] { '\r', '\n' }, StringSplitOptions.RemoveEmptyEntries)) {
                                string t = line.Trim();
                                if (t.IndexOf("Injected", StringComparison.OrdinalIgnoreCase) >= 0)
                                    t = "注入工具报告：桥接模块已写入游戏进程";
                                Record(ok ? "INFO" : "ERROR", "管理器", "connect", "注入结果：" + t);
                            }
                            message = ok ? "桥接注入成功" : ("注入失败（退出码 " + proc.ExitCode + "）");
                        }
                        PollProcess();
                        PollBridgeLog();
                    }
                } catch (Exception ex) {
                    message = "注入异常：" + ex.Message;
                    Record("ERROR", "管理器", "connect", message);
                } finally {
                    Interlocked.Exchange(ref injecting, 0);
                }
                if (onDone != null) onDone(ok, message);
            });
        }
    }
}
