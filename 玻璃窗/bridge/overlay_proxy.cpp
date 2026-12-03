// Compatibility surface for the v2.0.3 bridge. The loader owns the visible window.
#include "smartp/overlay_ui.h"
namespace smartp {
bool LoaderControl(const char*);
struct OverlayUi::Impl { bool attached=false; };
OverlayUi::OverlayUi():impl_(std::make_unique<Impl>()){}
OverlayUi::~OverlayUi()=default;
bool OverlayUi::Start(ToggleBus* bus,HWND){impl_->attached=bus!=nullptr;return impl_->attached;}
void OverlayUi::Stop(){impl_->attached=false;LoaderControl("IDLE");}
void OverlayUi::SetVisible(bool v){LoaderControl(v?"SHOW_SETTINGS":"HIDE_SETTINGS");}
void OverlayUi::ToggleVisible(){LoaderControl("TOGGLE_SETTINGS");}
bool OverlayUi::IsVisible()const{return LoaderControl("IS_VISIBLE");}
void OverlayUi::SetCollapsed(bool v){LoaderControl(v?"COLLAPSE":"EXPAND");}
bool OverlayUi::IsCollapsed()const{return LoaderControl("IS_COLLAPSED");}
bool OverlayUi::IsRunning()const{return impl_->attached;}
bool OverlayUi::RenderOnceToPngOrBmp(const wchar_t*,bool)const{return false;}
bool OverlayUi::RenderSnapshotToFile(ToggleBus*,const wchar_t*,bool,float){return false;}
int OverlayUi::RunStandalonePreview(ToggleBus*){return 1;}
}
