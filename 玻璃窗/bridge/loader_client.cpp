#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include "smartp/decider.h"
#include "plan_wire.h"

namespace smartp {
namespace {
constexpr DWORD kLimit=4*1024*1024;
struct Handle {
    HANDLE h;
    explicit Handle(HANDLE value):h(value){}
    ~Handle(){if(h && h!=INVALID_HANDLE_VALUE)CloseHandle(h);}
    Handle(const Handle&)=delete;
};
bool Exchange(HANDLE pipe,bool writing,void* buffer,DWORD bytes,DWORD& count,
              ULONGLONG deadline,bool& more) {
    Handle event(CreateEventW(nullptr,TRUE,FALSE,nullptr));
    if(!event.h)return false;
    OVERLAPPED op{};op.hEvent=event.h;
    count=0;more=false;
    BOOL ok=writing?WriteFile(pipe,buffer,bytes,&count,&op):ReadFile(pipe,buffer,bytes,&count,&op);
    if(ok)return true;
    DWORD error=GetLastError();
    if(error==ERROR_IO_PENDING){
        auto now=GetTickCount64();
        if(now>=deadline || WaitForSingleObject(event.h,static_cast<DWORD>(deadline-now))!=WAIT_OBJECT_0){
            CancelIoEx(pipe,&op);
            GetOverlappedResult(pipe,&op,&count,TRUE);
            return false;
        }
        if(GetOverlappedResult(pipe,&op,&count,FALSE))return true;
        error=GetLastError();
    }
    more=!writing && error==ERROR_MORE_DATA;
    return more;
}
std::string Request(const std::string& input) {
    DWORD session=0;
    if(!ProcessIdToSessionId(GetCurrentProcessId(),&session) || input.size()>kLimit)return {};
    const auto name=L"\\\\.\\pipe\\SmartP.Loader.v1."+std::to_wstring(session);
    Handle pipe(CreateFileW(name.c_str(),GENERIC_READ|GENERIC_WRITE,0,nullptr,OPEN_EXISTING,
        FILE_FLAG_OVERLAPPED|SECURITY_SQOS_PRESENT|SECURITY_ANONYMOUS,nullptr));
    if(pipe.h==INVALID_HANDLE_VALUE)return {};
    DWORD mode=PIPE_READMODE_MESSAGE;
    if(!SetNamedPipeHandleState(pipe.h,&mode,nullptr,nullptr))return {};
    const auto deadline=GetTickCount64()+850;
    DWORD count=0;bool more=false;
    if(!Exchange(pipe.h,true,const_cast<char*>(input.data()),DWORD(input.size()),count,deadline,more) ||
       count!=input.size())return {};
    std::string response;
    char chunk[8192];
    do {
        if(!Exchange(pipe.h,false,chunk,sizeof(chunk),count,deadline,more) ||
           count==0 || response.size()+count>kLimit)return {};
        response.append(chunk,count);
    }while(more);
    return response;
}
}
TurnPlan DecideTurn(const Snapshot& snap,const ToggleState& state,AutoSelectMode mode,ToggleState* degraded) {
    if(degraded)*degraded=state;
    TurnPlan native;
    native.round=snap.round;native.mode=mode;native.bypassedToNative=true;native.bypassReason="LOADER_NATIVE";
    if(!state.masterEnabled || !state.AnyRuleOrCoreEnabled() || snap.isSchemaBuildMode)return native;
    try{
        std::string prefix=mode==AutoSelectMode::MaxDamage?"TURN\tdamage\t":"TURN\twin\t";
        const auto response=Request(prefix+SerializeSnapshotJson(snap,false));
#ifdef SMARTP_TRANSPORT_TEST
        std::fprintf(stderr,"wire[%zu]: %.180s\n",response.size(),response.c_str());
#endif
        if(response.rfind("PLAN\t",0)==0)return wire::DecodePlan(response.substr(5),snap,mode);
    }catch(const std::exception& e){
#ifdef SMARTP_TRANSPORT_TEST
        std::fprintf(stderr,"invalid plan: %s\n",e.what());
#endif
    }
    return native;
}
bool LoaderControl(const char* command){return Request(command)=="OK";}
}
