using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.IO;
using System.Linq;
using System.Text;
using System.Text.RegularExpressions;
using System.Threading;
using System.Threading.Tasks;
using System.Web.Script.Serialization;

namespace LimbusLoader {
 public sealed class Manifest {
    public int api {get;set;}
    public string id {get;set;}
    public string name {get;set;}
    public string version {get;set;}
    public string description {get;set;}
    public string entry {get;set;}
    public string[] capabilities {get;set;}

    static bool ValidEntryName(string entry) {
        if(string.IsNullOrWhiteSpace(entry)) return false;
        if(entry!=entry.Trim()) return false;
        if(entry.StartsWith(".",StringComparison.Ordinal) || entry.Contains("..")) return false;
        if(entry.IndexOf('/')>=0 || entry.IndexOf('\\')>=0) return false;
        if(entry.IndexOfAny(Path.GetInvalidFileNameChars())>=0) return false;
        return Regex.IsMatch(entry,@"^[^\x00-\x1F\\/:*?""<>|]+\.exe$",RegexOptions.IgnoreCase);
    }

    public static Manifest Read(string path) {
        if(new FileInfo(path).Length>32768) throw new InvalidDataException("插件清单过大");
        var m=new JavaScriptSerializer().Deserialize<Manifest>(File.ReadAllText(path,Encoding.UTF8));
        if(m==null || m.api!=1 || !Regex.IsMatch(m.id??"","^[a-z0-9][a-z0-9._-]{0,63}$") ||
           string.IsNullOrWhiteSpace(m.name) || string.IsNullOrWhiteSpace(m.version) ||
           !ValidEntryName(m.entry) ||
           m.capabilities==null || m.capabilities.Length==0 ||
           m.capabilities.Any(c=>c!="decision" && c!="turn" && c!="settings"))
            throw new InvalidDataException("插件清单不兼容");
        if(!File.Exists(Path.Combine(Path.GetDirectoryName(path),m.entry))) throw new FileNotFoundException("插件入口不存在");
        return m;
    }
 }
 public sealed class Installed {
    public Manifest Info;
    public string Folder, Error="";
    public Worker Active;
    public bool Has(string cap){return Info.capabilities.Contains(cap);}
 }
 public sealed class Worker : IDisposable {
    readonly Process process=new Process();
    readonly object io=new object();
    readonly UTF8Encoding utf8=new UTF8Encoding(false);
    volatile bool stopping;
    readonly Queue<string> events=new Queue<string>();
    readonly List<string> recentStderr=new List<string>();
    bool draining;
    internal int Pid {get{return process.Id;}}
    public bool Alive {get {try{return !stopping && !process.HasExited;}catch{return false;}}}
    public Worker(Installed plugin,string data,Action exit,Action<string> onCrash) {
        Directory.CreateDirectory(data);
        var start=new ProcessStartInfo(Path.Combine(plugin.Folder,plugin.Info.entry),"--plugin");
        start.UseShellExecute=false;start.CreateNoWindow=true;start.WorkingDirectory=plugin.Folder;
        start.RedirectStandardInput=start.RedirectStandardOutput=start.RedirectStandardError=true;
        start.StandardOutputEncoding=start.StandardErrorEncoding=utf8;
        start.EnvironmentVariables["SMARTP_PLUGIN_DATA"]=data;
        process.StartInfo=start;
        process.EnableRaisingEvents=true;
        process.ErrorDataReceived+=(s,e)=>{
            if(string.IsNullOrEmpty(e.Data)) return;
            if(!stopping && e.Data=="HOST_EXIT"){ exit(); return; }
            lock(recentStderr){
                recentStderr.Add(e.Data);
                if(recentStderr.Count>8) recentStderr.RemoveAt(0);
            }
            if(!stopping && e.Data.StartsWith("CRASH\t",StringComparison.Ordinal) && onCrash!=null){
                onCrash("插件「"+plugin.Info.name+"」触发闪退保护："+e.Data.Substring(6).Replace('\t',' '));
            }
        };
        process.Exited+=(s,e)=>{
            if(stopping || onCrash==null) return;
            int code=0;
            try{ code=process.ExitCode; }catch{}
            string tail="";
            lock(recentStderr){
                if(recentStderr.Count>0) tail="；最近输出："+string.Join(" | ",recentStderr.ToArray());
            }
            onCrash(string.Format("插件「{0}」意外退出（退出码 0x{1:X8} / {1}）{2}",plugin.Info.name,code,tail));
        };
        try {
            process.Start();process.BeginErrorReadLine();
            if(ReadLine(5000)!="READY\t1") throw new InvalidDataException("插件握手失败");
        } catch { Dispose(); throw; }
    }
    string ReadLine(int timeout) {
        var read=process.StandardOutput.ReadLineAsync();
        if(!read.Wait(timeout)) throw new TimeoutException("插件响应超时");
        var line=read.Result;
        if(line==null || line.Length>4*1024*1024) throw new IOException("插件响应无效");
        return line;
    }
    void Write(string command) {
        var bytes=utf8.GetBytes(command+"\n");
        var stream=process.StandardInput.BaseStream;
        var task=stream.WriteAsync(bytes,0,bytes.Length);
        if(!task.Wait(1000)) throw new TimeoutException("插件未读取事件");
        stream.Flush();
    }
    public string Call(string command,int timeout) {
        lock(io) {
            if(!Alive) throw new IOException("插件已停止");
            try {Write(command);return ReadLine(timeout);}
            catch {Abort();throw;}
        }
    }
    public void Observe(string message) {
        lock(events){
            if(stopping)return;
            if(events.Count>=128){Abort();events.Clear();return;}
            events.Enqueue(message);
            if(draining)return;
            draining=true;
        }
        Task.Run((Action)Drain);
    }
    void Drain(){
        while(true){
            string command;
            lock(events){
                if(stopping || events.Count==0){events.Clear();draining=false;return;}
                command=events.Dequeue();
            }
            try{if(Call(command,1500)!="OK")Abort();}catch{Abort();}
        }
    }
    void Abort() {stopping=true;try{if(!process.HasExited)process.Kill();}catch{}}
    public void Dispose() {
        lock(io) {
            try {
                if(Alive){stopping=true;Write("STOP");process.StandardInput.Close();}
                if(!process.WaitForExit(900)) {Abort();process.WaitForExit(500);}
            } catch {Abort();}
            stopping=true;
            process.Dispose();
        }
    }
 }
 public sealed class Catalog : IDisposable {
    public readonly string Root,Data;
    public readonly GameMonitor Monitor=new GameMonitor();
    public readonly List<string> Problems=new List<string>();
    readonly object gate=new object();
    readonly Dictionary<string,Installed> items=new Dictionary<string,Installed>(StringComparer.OrdinalIgnoreCase);
    Dictionary<string,bool> enabled=new Dictionary<string,bool>();
    readonly string state;
    bool closing;
    long lastTurnTicks;
    public bool ReceivedTurn {get{return Interlocked.Read(ref lastTurnTicks)!=0;}}
    public event Action ExitRequested=delegate{};
    public Catalog(string root,string data) {
        Root=Path.GetFullPath(root);Data=data;
        Directory.CreateDirectory(Root);Directory.CreateDirectory(Data);
        state=Path.Combine(Data,"plugins.json");
        if(File.Exists(state)) enabled=new JavaScriptSerializer().Deserialize<Dictionary<string,bool>>(File.ReadAllText(state))
            ??new Dictionary<string,bool>();
        else enabled["smart-p"]=true;
        Scan();
    }
    public Installed[] All {get{lock(gate)return items.Values.OrderBy(p=>p.Info.name).ToArray();}}
    public void Scan() {
        lock(gate){
            Problems.Clear();
            foreach(var dir in Directory.GetDirectories(Root).OrderBy(x=>x,StringComparer.OrdinalIgnoreCase)){
                if(Path.GetFileName(dir).StartsWith("."))continue;
                var path=Path.Combine(dir,"plugin.json");if(!File.Exists(path))continue;
                try{
                    var m=Manifest.Read(path);
                    Installed existing;
                    if(items.TryGetValue(m.id,out existing)){
                        if(!string.Equals(existing.Folder,dir,StringComparison.OrdinalIgnoreCase))
                            throw new InvalidDataException("重复插件 ID "+m.id);
                        if(existing.Active==null)existing.Info=m;
                        continue;
                    }
                    items.Add(m.id,new Installed{Info=m,Folder=dir});
                }catch(Exception ex){Problems.Add(Path.GetFileName(dir)+" · "+ex.Message);}
            }
            foreach(var key in items.Where(x=>x.Value.Active==null && !File.Exists(Path.Combine(x.Value.Folder,"plugin.json"))).Select(x=>x.Key).ToArray())items.Remove(key);
        }
    }
    public void Restore(){
        foreach(var p in All) {
            bool on;
            if(enabled.TryGetValue(p.Info.id,out on)&&on)try{Set(p.Info.id,true,false);}catch(Exception e){p.Error=e.Message;}
        }
    }
    void Save(){
        var tmp=state+".tmp";
        File.WriteAllText(tmp,new JavaScriptSerializer().Serialize(enabled),new UTF8Encoding(false));
        if(File.Exists(state))File.Replace(tmp,state,null);else File.Move(tmp,state);
    }
    public void Set(string id,bool on,bool persist=true){
        lock(gate){
            if(closing)throw new InvalidOperationException("加载器正在退出");
            var p=items[id];
            if(p.Active!=null && !p.Active.Alive){p.Active.Dispose();p.Active=null;}
            if(on && p.Active==null){
                if(p.Has("decision") && items.Values.Any(x=>x.Active!=null && x.Active.Alive && x.Has("decision")))
                    throw new InvalidOperationException("启用前需停用当前选招插件");
                p.Active=new Worker(p,Path.Combine(Data,p.Info.id),()=>ExitRequested(),
                    msg=>Monitor.Record("ERROR","管理器","crash",msg));
                Monitor.Record("INFO","管理器","system","已启用插件："+p.Info.name+"（进程 "+p.Active.Pid+"）");
            }else if(!on && p.Active!=null){
                p.Active.Dispose();p.Active=null;
                Monitor.Record("INFO","管理器","system","已停用插件："+p.Info.name);
            }
            p.Error="";
            if(persist){enabled[id]=on;Save();}
        }
    }
    public void Settings(string id){
        lock(gate){
            Installed p=items[id];
            if(p.Active==null || !p.Has("settings") || p.Active.Call("SETTINGS",2600)!="OK")
                throw new InvalidOperationException("无法打开插件设置");
        }
    }
    public string Dispatch(string request){
        if(request=="PING")return "OK";
        if(request=="SHOW_SETTINGS" || request=="HIDE_SETTINGS" || request=="TOGGLE_SETTINGS" ||
           request=="IS_VISIBLE" || request=="IS_COLLAPSED" || request=="COLLAPSE" || request=="EXPAND"){
            lock(gate){
                Installed p;
                if(!items.TryGetValue("smart-p",out p) || p.Active==null || !p.Active.Alive)return "NO";
                try{return p.Active.Call(request=="SHOW_SETTINGS"?"SETTINGS":request,650);}
                catch{return "NO";}
            }
        }
        if(request=="IDLE"){foreach(var p in All){var w=p.Active;if(w!=null)w.Observe(request);}return "OK";}
        if(!(request.StartsWith("TURN\twin\t",StringComparison.Ordinal)||request.StartsWith("TURN\tdamage\t",StringComparison.Ordinal)))return "ERROR\tRequest";
        string turnMode=request.StartsWith("TURN\tdamage\t",StringComparison.Ordinal)?"damage":"win";
        var sw=Stopwatch.StartNew();
        Interlocked.Exchange(ref lastTurnTicks,DateTime.UtcNow.Ticks);
        Worker decision=null;
        lock(gate){
            if(closing)return "NATIVE";
            foreach(var p in items.Values){
                var w=p.Active;
                if(w==null || !w.Alive)continue;
                if(p.Has("decision"))decision=w;
                else if(p.Has("turn"))w.Observe(request);
            }
        }
        if(decision==null){Monitor.RecordTurn(turnMode,sw.Elapsed.TotalMilliseconds,"NO_DECISION_PLUGIN");return "NATIVE";}
        try{
            var answer=decision.Call(request,650);
            var outAnswer=answer.StartsWith("PLAN\t",StringComparison.Ordinal)?answer:"NATIVE";
            Monitor.RecordTurn(turnMode,sw.Elapsed.TotalMilliseconds,outAnswer);
            return outAnswer;
        }
        catch(Exception ex){
            Monitor.Record("ERROR","管理器","turn","插件选招超时/异常: "+ex.Message);
            Monitor.RecordTurn(turnMode,sw.Elapsed.TotalMilliseconds,"TIMEOUT");
            return "NATIVE";
        }
    }
    static void CopyTree(string src,string dst){
        if((File.GetAttributes(src)&FileAttributes.ReparsePoint)!=0)throw new IOException("插件目录含重解析点");
        Directory.CreateDirectory(dst);
        foreach(var file in Directory.GetFiles(src)){
            if((File.GetAttributes(file)&FileAttributes.ReparsePoint)!=0)throw new IOException("插件目录含重解析点");
            File.Copy(file,Path.Combine(dst,Path.GetFileName(file)));
        }
        foreach(var dir in Directory.GetDirectories(src))CopyTree(dir,Path.Combine(dst,Path.GetFileName(dir)));
    }
    public string Install(string manifest){
        var src=Path.GetDirectoryName(Path.GetFullPath(manifest));
        var m=Manifest.Read(manifest);
        var final=Path.Combine(Root,m.id);
        if(Directory.Exists(final)||All.Any(p=>p.Info.id==m.id))throw new IOException("此插件已安装");
        if((Root+Path.DirectorySeparatorChar).StartsWith(src.TrimEnd(Path.DirectorySeparatorChar)+Path.DirectorySeparatorChar,StringComparison.OrdinalIgnoreCase))
            throw new IOException("安装目录须与源目录分开");
        var stage=Path.Combine(Root,".install-"+Guid.NewGuid().ToString("N"));
        try{CopyTree(src,stage);Manifest.Read(Path.Combine(stage,"plugin.json"));Directory.Move(stage,final);}
        finally{if(Directory.Exists(stage))Directory.Delete(stage,true);}
        Scan();return m.name;
    }
    public void Dispose(){
        lock(gate){closing=true;foreach(var p in items.Values)if(p.Active!=null){p.Active.Dispose();p.Active=null;}}
    }
 }
}
