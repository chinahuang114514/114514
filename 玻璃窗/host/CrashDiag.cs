using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.IO;
using System.IO.Compression;
using System.Linq;
using System.Reflection;
using System.Text;
using System.Threading;
using System.Threading.Tasks;
using System.Windows.Forms;

namespace LimbusLoader {
    static class CrashDiag {
        static Func<GameMonitor> monitorProvider;
        static int installed;
        static int handlingUiCrash;

        public static string SmartPDir {
            get {
                return Path.Combine(
                    Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData),
                    "SmartP");
            }
        }

        public static string CrashesDir {
            get { return Path.Combine(SmartPDir, "crashes"); }
        }

        public static void Install(Func<GameMonitor> getMonitor) {
            monitorProvider = getMonitor;
            if (Interlocked.Exchange(ref installed, 1) != 0) return;

            try { Application.SetUnhandledExceptionMode(UnhandledExceptionMode.CatchException); } catch { }

            Application.ThreadException += (s, e) => {
                string path = WriteHostCrash("界面线程异常", e != null ? e.Exception : null);
                ShowCrashDialog("界面发生未处理异常", e != null ? e.Exception : null, path);
            };

            AppDomain.CurrentDomain.UnhandledException += (s, e) => {
                var ex = e != null ? (e.ExceptionObject as Exception) : null;
                string path = WriteHostCrash(e != null && e.IsTerminating ? "致命未处理异常" : "后台线程异常", ex);
                if (e != null && e.IsTerminating) {
                    ShowCrashDialog("程序遇到致命异常即将退出", ex, path);
                }
            };

            TaskScheduler.UnobservedTaskException += (s, e) => {
                if (e == null) return;
                WriteHostCrash("异步任务异常", e.Exception);
                e.SetObserved();
            };
        }

        public static string WriteHostCrash(string origin, Exception ex) {
            try {
                Directory.CreateDirectory(CrashesDir);
                var now = DateTime.Now;
                string fileName = string.Format("host-crash-{0:yyyyMMdd-HHmmss}.txt", now);
                string path = Path.Combine(CrashesDir, fileName);

                var sb = new StringBuilder();
                sb.AppendLine("=== 玻璃窗管理器 闪退诊断报告 ===");
                sb.AppendFormat("时间(本地): {0:yyyy-MM-dd HH:mm:ss.fff}\r\n", now);
                sb.AppendFormat("异常来源: {0}\r\n", origin ?? "未知");
                sb.AppendFormat("程序版本: {0}\r\n", Assembly.GetExecutingAssembly().GetName().Version);
                sb.AppendFormat("系统版本: {0} (64位系统={1}, 64位进程={2})\r\n",
                    Environment.OSVersion, Environment.Is64BitOperatingSystem, Environment.Is64BitProcess);
                sb.AppendFormat(".NET 运行时: {0}\r\n", Environment.Version);
                try {
                    using (var cur = Process.GetCurrentProcess()) {
                        sb.AppendFormat("进程 PID: {0} | 内存占用: {1:0.0} MB\r\n",
                            cur.Id, cur.WorkingSet64 / (1024.0 * 1024.0));
                    }
                } catch { }

                sb.AppendLine();
                sb.AppendLine("--- 异常详情 ---");
                if (ex == null) {
                    sb.AppendLine("(无异常对象)");
                } else {
                    int depth = 0;
                    for (Exception cur = ex; cur != null && depth < 8; cur = cur.InnerException, depth++) {
                        sb.AppendFormat("[层级 {0}] {1}: {2}\r\n", depth, cur.GetType().FullName, cur.Message);
                        if (!string.IsNullOrEmpty(cur.StackTrace)) {
                            sb.AppendLine(cur.StackTrace);
                        }
                        sb.AppendLine();
                    }
                }

                GameMonitor mon = null;
                try { if (monitorProvider != null) mon = monitorProvider(); } catch { }
                if (mon != null) {
                    try {
                        var snap = mon.GetSnapshot(0, "");
                        sb.AppendLine("--- 当前连接状态 ---");
                        sb.AppendFormat("摘要: {0}\r\n详情: {1}\r\n", snap.Summary, snap.Detail);
                        sb.AppendLine();
                        sb.AppendLine("--- 最近 40 条事件日志 ---");
                        long ver;
                        var evs = mon.SnapshotEvents(out ver);
                        int start = Math.Max(0, evs.Length - 40);
                        for (int i = start; i < evs.Length; i++) {
                            sb.AppendFormat("{0:HH:mm:ss.fff} [{1}][{2}] {3}\r\n",
                                evs[i].LocalTime, evs[i].Source, evs[i].Category, evs[i].Text);
                        }
                    } catch { }
                    try {
                        string msg = ex != null ? ex.GetBaseException().Message : "未知异常";
                        mon.Record("ERROR", "管理器", "crash",
                            string.Format("捕获到{0}：{1}（诊断报告：{2}）", origin, msg, fileName));
                    } catch { }
                }

                File.WriteAllText(path, sb.ToString(), new UTF8Encoding(false));
                return path;
            } catch {
                return "";
            }
        }

        static void ShowCrashDialog(string title, Exception ex, string reportPath) {
            if (Interlocked.Exchange(ref handlingUiCrash, 1) != 0) return;
            try {
                string reason = ex != null ? ex.GetBaseException().Message : "未知错误";
                string body = string.Format(
                    "{0}：\r\n{1}\r\n\r\n已自动生成闪退诊断报告：\r\n{2}\r\n\r\n是否打开诊断报告目录以便反馈排查？",
                    title, reason, string.IsNullOrEmpty(reportPath) ? CrashesDir : reportPath);
                var res = MessageBox.Show(body, "玻璃窗 · 闪退诊断", MessageBoxButtons.YesNo, MessageBoxIcon.Error);
                if (res == DialogResult.Yes) {
                    try {
                        if (!string.IsNullOrEmpty(reportPath) && File.Exists(reportPath)) {
                            Process.Start("explorer.exe", "/select,\"" + reportPath + "\"");
                        } else {
                            Directory.CreateDirectory(CrashesDir);
                            Process.Start("explorer.exe", CrashesDir);
                        }
                    } catch { }
                }
            } catch {
            } finally {
                Interlocked.Exchange(ref handlingUiCrash, 0);
            }
        }

        public static string ExportBundle(string baseDir, GameMonitor monitor, Catalog catalog, bool openExplorer = true) {
            Directory.CreateDirectory(SmartPDir);
            var now = DateTime.Now;
            string zipName = string.Format("玻璃窗-诊断包-{0:yyyyMMdd-HHmmss}.zip", now);
            string zipPath = Path.Combine(SmartPDir, zipName);
            string stage = Path.Combine(Path.GetTempPath(), "glasswindow-diag-" + Guid.NewGuid().ToString("N"));
            Directory.CreateDirectory(stage);

            try {
                // 1. 环境与状态摘要
                var sb = new StringBuilder();
                sb.AppendLine("=== 玻璃窗一键诊断摘要 ===");
                sb.AppendFormat("导出时间(本地): {0:yyyy-MM-dd HH:mm:ss}\r\n", now);
                sb.AppendFormat("管理器版本: {0}\r\n", Assembly.GetExecutingAssembly().GetName().Version);
                sb.AppendFormat("程序目录: {0}\r\n", baseDir);
                sb.AppendFormat("系统版本: {0} (64位系统={1}, 64位进程={2})\r\n",
                    Environment.OSVersion, Environment.Is64BitOperatingSystem, Environment.Is64BitProcess);
                sb.AppendFormat(".NET 版本: {0}\r\n", Environment.Version);
                sb.AppendFormat("主屏工作区: {0}\r\n", Screen.PrimaryScreen != null ? Screen.PrimaryScreen.WorkingArea.ToString() : "unknown");
                sb.AppendFormat("自动按P标志(auto-press.flag): {0}\r\n", monitor != null && monitor.AutoPressEnabled ? "开启" : "关闭(默认)");
                sb.AppendFormat("保存回合快照(dump-turns.flag): {0}\r\n", monitor != null && monitor.DumpTurnsEnabled ? "开启" : "关闭");
                sb.AppendLine();

                sb.AppendLine("--- 运行中相关进程 ---");
                try {
                    foreach (var name in new[] { "LimbusCompany", "玻璃窗", "玻璃窗.智能P键", "SmartP.Strategy" }) {
                        var procs = Process.GetProcessesByName(name);
                        for (int i = 0; i < procs.Length; i++) {
                            var p = procs[i];
                            try {
                                sb.AppendFormat("  {0} PID={1} 内存={2:0.0}MB 启动={3}\r\n",
                                    p.ProcessName, p.Id, p.WorkingSet64 / (1024.0 * 1024.0), SafeStartTime(p));
                            } catch {
                                sb.AppendFormat("  {0} PID={1}\r\n", p.ProcessName, p.Id);
                            } finally {
                                p.Dispose();
                            }
                        }
                    }
                } catch { }
                sb.AppendLine();

                sb.AppendLine("--- 程序目录文件清单 ---");
                try {
                    if (Directory.Exists(baseDir)) {
                        foreach (var f in Directory.GetFiles(baseDir, "*", SearchOption.AllDirectories)) {
                            var fi = new FileInfo(f);
                            string rel = f.Substring(baseDir.TrimEnd('\\', '/').Length).TrimStart('\\', '/');
                            string ver = "";
                            try {
                                var fvi = FileVersionInfo.GetVersionInfo(f);
                                if (!string.IsNullOrEmpty(fvi.FileVersion)) ver = " v" + fvi.FileVersion;
                            } catch { }
                            sb.AppendFormat("  {0} ({1} B{2}, {3:yyyy-MM-dd HH:mm:ss})\r\n",
                                rel, fi.Length, ver, fi.LastWriteTime);
                        }
                    }
                } catch { }
                sb.AppendLine();

                if (catalog != null) {
                    sb.AppendLine("--- 已加载插件 ---");
                    foreach (var p in catalog.All) {
                        sb.AppendFormat("  {0} ({1} v{2}) 运行={3} 错误={4}\r\n",
                            p.Info.name, p.Info.id, p.Info.version,
                            p.Active != null && p.Active.Alive ? "是" : "否",
                            string.IsNullOrEmpty(p.Error) ? "无" : p.Error);
                    }
                    foreach (var prob in catalog.Problems) {
                        sb.AppendLine("  [加载异常] " + prob);
                    }
                    sb.AppendLine();
                }

                if (monitor != null) {
                    var snap = monitor.GetSnapshot(catalog != null ? catalog.Problems.Count : 0,
                        catalog != null && catalog.Problems.Count > 0 ? catalog.Problems[0] : "");
                    sb.AppendLine("--- 连接状态快照 ---");
                    sb.AppendFormat("  摘要: {0}\r\n  详情: {1}\r\n\r\n", snap.Summary, snap.Detail);

                    sb.AppendLine("--- 最近 200 条事件日志 ---");
                    long ver;
                    var evs = monitor.SnapshotEvents(out ver);
                    int start = Math.Max(0, evs.Length - 200);
                    for (int i = start; i < evs.Length; i++) {
                        sb.AppendFormat("  {0:HH:mm:ss.fff} [{1}][{2}][{3}] {4}\r\n",
                            evs[i].LocalTime, evs[i].Level, evs[i].Source, evs[i].Category, evs[i].Text);
                    }
                }
                File.WriteAllText(Path.Combine(stage, "00-环境与状态摘要.txt"), sb.ToString(), new UTF8Encoding(false));

                // 2. smartp.log (tail up to 2MB so zip stays small and fast)
                string logPath = Path.Combine(SmartPDir, "smartp.log");
                CopyTailFile(logPath, Path.Combine(stage, "smartp.log"), 2 * 1024 * 1024);

                // 3. crashes/ (all .txt reports + latest .dmp if <= 10MB)
                if (Directory.Exists(CrashesDir)) {
                    string cDst = Path.Combine(stage, "crashes");
                    Directory.CreateDirectory(cDst);
                    var txts = Directory.GetFiles(CrashesDir, "*.txt")
                        .OrderByDescending(x => File.GetLastWriteTimeUtc(x))
                        .Take(20);
                    foreach (var f in txts) {
                        SafeCopy(f, Path.Combine(cDst, Path.GetFileName(f)));
                    }
                    var latestDmp = Directory.GetFiles(CrashesDir, "*.dmp")
                        .OrderByDescending(x => File.GetLastWriteTimeUtc(x))
                        .FirstOrDefault();
                    if (latestDmp != null) {
                        var fi = new FileInfo(latestDmp);
                        if (fi.Length <= 10 * 1024 * 1024) {
                            SafeCopy(latestDmp, Path.Combine(cDst, fi.Name));
                        }
                    }
                }

                // 4. Config files
                string cfgDst = Path.Combine(stage, "config");
                Directory.CreateDirectory(cfgDst);
                SafeCopy(Path.Combine(SmartPDir, "Loader", "plugins.json"), Path.Combine(cfgDst, "plugins.json"));
                SafeCopy(Path.Combine(SmartPDir, "Loader", "smart-p", "toggles.ini"), Path.Combine(cfgDst, "smart-p-toggles.ini"));
                SafeCopy(Path.Combine(SmartPDir, "toggles.ini"), Path.Combine(cfgDst, "legacy-toggles.ini"));

                // 5. Latest 3 turn snapshots (if any)
                string turnsDir = Path.Combine(SmartPDir, "turns");
                if (Directory.Exists(turnsDir)) {
                    var latestTurns = Directory.GetFiles(turnsDir, "*.json")
                        .OrderByDescending(x => File.GetLastWriteTimeUtc(x))
                        .Take(3)
                        .ToArray();
                    if (latestTurns.Length > 0) {
                        string tDst = Path.Combine(stage, "turns");
                        Directory.CreateDirectory(tDst);
                        foreach (var f in latestTurns) SafeCopy(f, Path.Combine(tDst, Path.GetFileName(f)));
                    }
                }

                if (File.Exists(zipPath)) File.Delete(zipPath);
                ZipFile.CreateFromDirectory(stage, zipPath, CompressionLevel.Optimal, false);

                if (monitor != null) {
                    monitor.Record("INFO", "管理器", "crash", "已导出闪退诊断包：" + zipPath);
                }
                if (openExplorer) {
                    try { Process.Start("explorer.exe", "/select,\"" + zipPath + "\""); } catch { }
                }
                return zipPath;
            } finally {
                try { if (Directory.Exists(stage)) Directory.Delete(stage, true); } catch { }
            }
        }

        static string SafeStartTime(Process p) {
            try { return p.StartTime.ToString("yyyy-MM-dd HH:mm:ss"); } catch { return "未知"; }
        }

        static void SafeCopy(string src, string dst) {
            try {
                if (!File.Exists(src)) return;
                using (var input = new FileStream(src, FileMode.Open, FileAccess.Read, FileShare.ReadWrite | FileShare.Delete))
                using (var output = new FileStream(dst, FileMode.Create, FileAccess.Write, FileShare.None)) {
                    input.CopyTo(output);
                }
            } catch { }
        }

        static void CopyTailFile(string src, string dst, int maxBytes) {
            try {
                if (!File.Exists(src)) return;
                using (var input = new FileStream(src, FileMode.Open, FileAccess.Read, FileShare.ReadWrite | FileShare.Delete))
                using (var output = new FileStream(dst, FileMode.Create, FileAccess.Write, FileShare.None)) {
                    if (input.Length > maxBytes) {
                        input.Seek(input.Length - maxBytes, SeekOrigin.Begin);
                    }
                    input.CopyTo(output);
                }
            } catch { }
        }
    }
}
