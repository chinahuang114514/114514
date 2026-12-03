using System;
using System.IO;
using System.IO.Pipes;
using System.Security.AccessControl;
using System.Security.Principal;
using System.Text;
using System.Threading.Tasks;
using System.Diagnostics;
namespace LimbusLoader {
 public sealed class Bus:IDisposable {
    readonly Catalog catalog;
    readonly object gate=new object();
    readonly string name;
    NamedPipeServerStream waiting;
    bool ended;
    public static string Name {get{return "SmartP.Loader.v1."+Process.GetCurrentProcess().SessionId;}}
    public Bus(Catalog catalog,string name) {this.catalog=catalog;this.name=name;Listen();}
    void Listen(){
        lock(gate){
            if(ended)return;
            var acl=new PipeSecurity();
            acl.SetAccessRuleProtection(true,false);
            acl.AddAccessRule(new PipeAccessRule(WindowsIdentity.GetCurrent().User,PipeAccessRights.FullControl,AccessControlType.Allow));
            var pipe=new NamedPipeServerStream(name,PipeDirection.InOut,16,PipeTransmissionMode.Message,PipeOptions.Asynchronous,65536,65536,acl);
            waiting=pipe;
            pipe.BeginWaitForConnection(ar=>{
                try{
                    pipe.EndWaitForConnection(ar);
                    lock(gate){if(ended){pipe.Dispose();return;}waiting=null;}
                    try{Listen();}catch(IOException){/* The last slot restarts the listener when released. */}
                    Serve(pipe);
                }catch(ObjectDisposedException){pipe.Dispose();}catch(IOException){pipe.Dispose();}
            },null);
        }
    }
    async void Serve(NamedPipeServerStream pipe){
        using(pipe)try{
            var block=new byte[16384];var utf8=new UTF8Encoding(false,true);
            using(var request=new MemoryStream()){
                do{
                    var read=pipe.ReadAsync(block,0,block.Length);
                    if(await Task.WhenAny(read,Task.Delay(1800)).ConfigureAwait(false)!=read)return;
                    int n=await read.ConfigureAwait(false);if(n==0 || request.Length+n>4*1024*1024)return;
                    request.Write(block,0,n);
                }while(!pipe.IsMessageComplete);
                var response=utf8.GetBytes(catalog.Dispatch(utf8.GetString(request.ToArray())));
                var write=pipe.WriteAsync(response,0,response.Length);
                if(await Task.WhenAny(write,Task.Delay(1800)).ConfigureAwait(false)==write)await write.ConfigureAwait(false);
            }
        }catch(IOException){}catch(ObjectDisposedException){}catch(ArgumentException){}
        finally{lock(gate){if(!ended && waiting==null)try{Listen();}catch(IOException){}}}
    }
    public void Dispose(){lock(gate){ended=true;if(waiting!=null)waiting.Dispose();waiting=null;}}
 }
}
