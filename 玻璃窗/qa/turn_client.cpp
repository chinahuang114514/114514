#include "smartp/decider.h"
#include "plan_wire.h"
#include <iostream>
int main(int argc,char** argv) {
    smartp::Snapshot snap;std::string error;
    if(argc<2 || !smartp::LoadSnapshotFromFile(argv[1],snap,&error)){std::cerr<<error;return 2;}
    smartp::ToggleState toggles;toggles.ResetDefaults();
    const auto mode=argc>=3 && std::string(argv[2])=="damage"?smartp::AutoSelectMode::MaxDamage:smartp::AutoSelectMode::WinRate;
    const auto plan=smartp::DecideTurn(snap,toggles,mode);
    std::cout<<smartp::wire::EncodePlan(plan)<<std::endl;
    return 0;
}
