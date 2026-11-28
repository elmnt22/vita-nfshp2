#include "indep/inc/CustomControls.hpp"

#include <cstdio>
#include <string>

namespace hp2::controls {
namespace {
struct State {
    std::string path;
    std::uint16_t physical{0xffffu};
    bool enabled{};
    bool driving{};
    std::uint16_t raw{};
    Route route=IdentityRoute();
};
State& Global() {static State state;return state;}

// helpGlyphs order in FlailerTextRasterState: code 128+i.
constexpr Ps2Button GlyphButtons[16]{
    Ps2Button::Start,Ps2Button::Select,Ps2Button::Up,Ps2Button::Down,Ps2Button::Left,Ps2Button::Right,
    Ps2Button::Cross,Ps2Button::Triangle,Ps2Button::Square,Ps2Button::Circle,
    Ps2Button::L1,Ps2Button::R1,Ps2Button::L2,Ps2Button::R2,Ps2Button::L3,Ps2Button::R3};
// Same authored pressure channels as platform::SetButton.
constexpr std::int8_t Pressure[16]{-1,-1,-1,-1,2,0,3,1,10,11,8,9,4,5,6,7};

bool Valid(const Route& route,std::uint16_t physical)
{
    // A logical button may be produced by one physical button at most, and
    // the locked buttons (Start, D-pad Left/Right) always stay themselves.
    // Entries for buttons this host does not have are never read.
    std::uint16_t seen{};
    for(int i=0;i<16;++i) {
        const auto target=route[static_cast<std::size_t>(i)];
        if(target==Unbound || !(physical&(1u<<i)))continue;
        if(target<0 || target>15 || (seen&(1u<<target)))return false;
        seen|=static_cast<std::uint16_t>(1u<<target);
    }
    for(const auto locked:{Ps2Button::Start,Ps2Button::Left,Ps2Button::Right}) {
        const auto index=static_cast<std::size_t>(locked);
        if((physical&(1u<<index)) && route[index]!=static_cast<std::int8_t>(index))return false;
    }
    return true;
}

void Load(State& state)
{
    std::FILE* file=std::fopen(state.path.c_str(),"r");
    if(!file)return;
    int enabled{};Route route{};bool ok=std::fscanf(file," custom %d route",&enabled)==1;
    for(auto& value:route) {int v{};ok=ok && std::fscanf(file,"%d",&v)==1;value=static_cast<std::int8_t>(v);}
    std::fclose(file);
    if(!ok || !Valid(route,state.physical))return;
    state.enabled=enabled!=0;state.route=route;
}
}

void Initialize(const char* path,std::uint16_t physicalButtons)
{
    auto& state=Global();
    state.path=path?path:"";state.physical=physicalButtons;
    state.enabled=false;state.route=IdentityRoute();
    if(!state.path.empty())Load(state);
}
std::uint16_t PhysicalButtons() noexcept {return Global().physical;}
bool Enabled() noexcept {return Global().enabled;}
void SetEnabled(bool enabled) noexcept {Global().enabled=enabled;}
const Route& CurrentRoute() noexcept {return Global().route;}
void SetRoute(const Route& route) noexcept {if(Valid(route,Global().physical))Global().route=route;}
Route IdentityRoute() noexcept
{
    Route route{};
    for(int i=0;i<16;++i)route[static_cast<std::size_t>(i)]=static_cast<std::int8_t>(i);
    return route;
}

bool Save()
{
    const auto& state=Global();
    if(state.path.empty())return false;
    const auto temporary=state.path+".tmp";
    std::FILE* file=std::fopen(temporary.c_str(),"w");
    if(!file)return false;
    std::fprintf(file,"custom %d\nroute",state.enabled?1:0);
    for(const auto value:state.route)std::fprintf(file," %d",value);
    std::fprintf(file,"\n");
    const bool written=std::fflush(file)==0;
    if(std::fclose(file)!=0 || !written) {std::remove(temporary.c_str());return false;}
    std::remove(state.path.c_str());
    return std::rename(temporary.c_str(),state.path.c_str())==0;
}

int PhysicalFor(const Route& route,Ps2Button logical) noexcept
{
    const auto physical=PhysicalButtons();
    for(int i=0;i<16;++i)
        if((physical&(1u<<i)) && route[static_cast<std::size_t>(i)]==static_cast<std::int8_t>(logical))return i;
    return -1;
}

void Bind(Route& route,Ps2Button logical,Ps2Button physical) noexcept
{
    const auto from=PhysicalFor(route,logical);
    const auto to=static_cast<std::size_t>(physical);
    if(from==static_cast<int>(to))return;
    const auto previous=route[to];
    route[to]=static_cast<std::int8_t>(logical);
    if(from>=0)route[static_cast<std::size_t>(from)]=previous;
}

bool ButtonFromGlyph(std::uint32_t code,Ps2Button& button) noexcept
{
    if(code<128u || code>=144u)return false;
    button=GlyphButtons[code-128u];return true;
}
std::uint32_t GlyphFor(Ps2Button button) noexcept
{
    for(std::uint32_t i=0;i<16;++i)if(GlyphButtons[i]==button)return 128u+i;
    return 0;
}
std::uint32_t CustomGlyph(const Route& route,std::uint32_t code) noexcept
{
    Ps2Button logical{};
    if(!ButtonFromGlyph(code,logical))return code;
    const auto physical=PhysicalFor(route,logical);
    return physical<0?0u:GlyphFor(static_cast<Ps2Button>(physical));
}

void SetDriving(bool driving) noexcept {Global().driving=driving;}
bool Driving() noexcept {return Global().driving;}
std::uint16_t RawHeld() noexcept {return Global().raw;}

void Apply(platform::ControllerState& state) noexcept
{
    auto& global=Global();
    global.raw=state.connected?state.held:0;
    if(!state.connected || !global.enabled || !global.driving)return;
    platform::ControllerState routed=state;
    routed.held=0;routed.pressures={};
    for(int i=0;i<16;++i) {
        if(!(state.held&(1u<<i)))continue;
        const auto target=global.route[static_cast<std::size_t>(i)];
        if(target==Unbound)continue;
        const auto channel=Pressure[i];
        const std::uint8_t pressure=channel>=0?state.pressures[static_cast<std::size_t>(channel)]:255;
        platform::SetButton(routed,static_cast<Ps2Button>(target),true,pressure?pressure:255);
    }
    state=routed;
}
}
