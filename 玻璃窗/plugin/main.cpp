#include "smartp/decider.h"
#include "smartp/overlay_ui.h"
#include "smartp/config.h"
#include "plan_wire.h"
#include <iostream>
#include <filesystem>
#include <fstream>
#include <string>
#include <windows.h>
namespace fs=std::filesystem;
namespace smartp {
std::string WideToUtf8(const std::wstring& value) {
    if (value.empty()) return {};
    int n=WideCharToMultiByte(CP_UTF8,0,value.data(),int(value.size()),nullptr,0,nullptr,nullptr);
    std::string result(n,0);
    if(n) WideCharToMultiByte(CP_UTF8,0,value.data(),int(value.size()),result.data(),n,nullptr,nullptr);
    return result;
}
std::wstring GetLocalAppDataSmartPDir() {
    const wchar_t* base = _wgetenv(L"LOCALAPPDATA");
    if(!base) throw std::runtime_error("LOCALAPPDATA unavailable");
    return (fs::path(base)/L"SmartP").wstring();
}
}
static void ExitHost() { std::cerr << "HOST_EXIT" << std::endl; }

static void SyncAutoPressFlag(bool enabled) {
    try {
        std::error_code ec;
        const auto dir = fs::path(smartp::GetLocalAppDataSmartPDir());
        const auto flag = dir / L"auto-press.flag";
        if (enabled) {
            fs::create_directories(dir, ec);
            std::ofstream out(flag, std::ios::binary | std::ios::trunc);
        } else {
            fs::remove(flag, ec);
        }
    } catch (...) {
    }
}

int main(int argc,char** argv) {
    using namespace smartp;
    if(argc!=2 || std::string(argv[1])!="--plugin") return 2;
    ToggleBus bus;
    bus.InitFromRegistry();
    size_t count=0; const auto* metas=GetBuiltinRuleMetas(count);
    const wchar_t* profile=_wgetenv(L"SMARTP_PLUGIN_DATA");
    const auto path = profile ? (fs::path(profile)/L"toggles.ini").wstring() : ToggleStore::DefaultPath();
    fs::create_directories(fs::path(path).parent_path());
    auto initial=bus.GetSnapshot();
    bool found=false;
    if(!ToggleStore::Load(initial,metas,count,path,&found)) return 2;
    if(!found && path!=ToggleStore::DefaultPath()) {
        ToggleStore::Load(initial,metas,count,ToggleStore::DefaultPath());
    }
    bus.ApplyState(initial,false);
    SyncAutoPressFlag(initial.autoPressP);
    bus.AddChangeCallback([&](const ToggleState& state){
        ToggleStore::Save(state,metas,count,path);
        SyncAutoPressFlag(state.autoPressP);
    });
    bus.SetRuntimeFlags(true,true,false);
    OverlayUi ui;
    if (!ui.Start(&bus,nullptr,ExitHost,false)) return 3;
    std::cout << "READY\t1" << std::endl;
    for(std::string line;std::getline(std::cin,line);) {
        // The Framework process launcher can prefix the first UTF-8 command with a BOM.
        if(line.compare(0,3,"\xEF\xBB\xBF")==0) line.erase(0,3);
        if(line=="STOP") break;
        if(line=="SETTINGS") {
            const bool ok=ui.IsRunning() || ui.Start(&bus,nullptr,ExitHost);
            if(ok) ui.SetVisible(true);
            std::cout << (ok?"OK":"ERROR\tSettings") << std::endl;
        } else if(line=="HIDE_SETTINGS" || line=="TOGGLE_SETTINGS" || line=="COLLAPSE" || line=="EXPAND") {
            if(line=="HIDE_SETTINGS") ui.SetVisible(false);
            else if(line=="TOGGLE_SETTINGS") ui.ToggleVisible();
            else ui.SetCollapsed(line=="COLLAPSE");
            std::cout << "OK" << std::endl;
        } else if(line=="IS_VISIBLE" || line=="IS_COLLAPSED") {
            const bool value=line=="IS_VISIBLE"?ui.IsVisible():ui.IsCollapsed();
            std::cout << (value?"OK":"NO") << std::endl;
        } else if(line=="IDLE") {
            bus.SetRuntimeFlags(true,true,false);
            std::cout << "OK" << std::endl;
        } else if(line.rfind("TURN\t",0)==0) {
            const auto sep=line.find('\t',5);
            Snapshot snap;
            if(sep==std::string::npos || (line.substr(5,sep-5)!="win" && line.substr(5,sep-5)!="damage") ||
               !DeserializeSnapshotJson(line.substr(sep+1),snap)) {
                std::cout << "ERROR\tSnapshot" << std::endl;continue;
            }
            const auto mode=line.substr(5,sep-5)=="damage"?AutoSelectMode::MaxDamage:AutoSelectMode::WinRate;
            if(fs::exists(fs::path(GetLocalAppDataSmartPDir())/L"dump-turns.flag")) {
                std::error_code ec;
                const auto dir=fs::path(GetLocalAppDataSmartPDir())/L"turns";
                fs::create_directories(dir,ec);
                SYSTEMTIME st{}; GetLocalTime(&st);
                wchar_t name[64]{};
                swprintf_s(name,L"%04d%02d%02d-%02d%02d%02d-%s.json",st.wYear,st.wMonth,st.wDay,
                           st.wHour,st.wMinute,st.wSecond,mode==AutoSelectMode::MaxDamage?L"dmg":L"win");
                std::ofstream out(dir/name,std::ios::binary);
                out<<line.substr(sep+1);
            }
            auto state=bus.GetSnapshot(), degraded=state;
            const auto plan=DecideTurn(snap,state,mode,&degraded);
            for(size_t i=0;i<count;++i) bus.SetDegraded(i,degraded.degraded[i],degraded.degradedReason[i]);
            auto stats=bus.GetStats();
            stats.inBattle=!snap.mySlots.empty(); ++stats.resolvedCount; stats.ruleHitCount+=plan.ruleHitCount;
            stats.overrideCount+=plan.OverrideCount(); bus.UpdateStats(stats);
            std::cout << "PLAN\t" << wire::EncodePlan(plan) << std::endl;
        } else {
            std::cout << "ERROR\tUnknown request" << std::endl;
        }
    }
    ui.Stop();
    return 0;
}
