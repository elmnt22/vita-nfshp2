// Custom controller configuration: routing, swaps, glyphs and the settings file.
// Build: c++ -std=c++17 -I. tools/tests/custom_controls.cpp indep/src/customcontrols.cpp
#include "indep/inc/CustomControls.hpp"
#include <cassert>
#include <cstdio>

// The engine's SetButton lives in src/joysticke.cpp; same contract here.
namespace hp2::platform {
void SetButton(ControllerState& state,Ps2Button button,bool pressed,std::uint8_t pressure) noexcept
{
    constexpr std::int8_t channels[16]{-1,-1,-1,-1,2,0,3,1,10,11,8,9,4,5,6,7};
    const auto bit=static_cast<unsigned>(button);
    if(pressed)state.held|=static_cast<std::uint16_t>(1u<<bit);
    else state.held&=static_cast<std::uint16_t>(~(1u<<bit));
    if(channels[bit]>=0)state.pressures[static_cast<std::size_t>(channels[bit])]=pressed?pressure:0;
}
}

int main()
{
    using namespace hp2;
    using B=controls::Ps2Button;
    const auto bit=[](B b){return static_cast<std::uint16_t>(1u<<static_cast<unsigned>(b));};
    // Vita: every PS2 button except L2/R2/L3/R3.
    const std::uint16_t vita=static_cast<std::uint16_t>(0xffffu&~(bit(B::L2)|bit(B::R2)|bit(B::L3)|bit(B::R3)));
    const char* path="custom_controls_test.cfg";
    std::remove(path);
    controls::Initialize(path,vita);
    assert(!controls::Enabled());
    assert(controls::CurrentRoute()==controls::IdentityRoute());

    // Swap: Horn (Circle) onto Select gives Select's old target to Circle.
    auto route=controls::IdentityRoute();
    controls::Bind(route,B::Circle,B::Select);
    assert(route[static_cast<std::size_t>(B::Select)]==static_cast<std::int8_t>(B::Circle));
    assert(route[static_cast<std::size_t>(B::Circle)]==static_cast<std::int8_t>(B::Select));
    // R3 (Speed Boost) has no Vita button: binding it to Down leaves Down's
    // old target (D-pad Down, unused while driving) unbound.
    controls::Bind(route,B::R3,B::Down);
    assert(route[static_cast<std::size_t>(B::Down)]==static_cast<std::int8_t>(B::R3));
    assert(controls::PhysicalFor(route,B::Down)==-1);
    // Rebinding to the same button changes nothing.
    const auto before=route;controls::Bind(route,B::R3,B::Down);assert(route==before);

    // Glyphs: Circle's row now shows Select; R2 (no Vita button) is blank;
    // non-button glyphs (sticks, 150) pass through.
    assert(controls::GlyphFor(B::Start)==128u && controls::GlyphFor(B::R3)==143u);
    assert(controls::CustomGlyph(route,controls::GlyphFor(B::Circle))==controls::GlyphFor(B::Select));
    assert(controls::CustomGlyph(route,controls::GlyphFor(B::R3))==controls::GlyphFor(B::Down));
    assert(controls::CustomGlyph(route,controls::GlyphFor(B::R2))==0u);
    assert(controls::CustomGlyph(route,150u)==150u);

    // Routing applies only when enabled and driving; raw input is always kept.
    controls::SetRoute(route);
    platform::ControllerState state;state.connected=true;
    platform::SetButton(state,B::Select,true,255);platform::SetButton(state,B::Cross,true,200);
    auto copy=state;controls::Apply(copy);
    assert(copy.held==state.held && controls::RawHeld()==state.held);
    controls::SetEnabled(true);controls::SetDriving(false);
    copy=state;controls::Apply(copy);assert(copy.held==state.held);
    controls::SetDriving(true);
    copy=state;controls::Apply(copy);
    assert(copy.held==(bit(B::Circle)|bit(B::Cross)));
    assert(controls::RawHeld()==state.held);
    assert(copy.pressures[6]==200 && copy.pressures[5]==255); // Cross keeps its pressure; Circle full
    assert(copy.sticks==state.sticks);

    // Save and load.
    assert(controls::Save());
    controls::Initialize(path,vita);
    assert(controls::Enabled() && controls::CurrentRoute()==route);
    // A route that moves a locked button (Start) is rejected on load.
    if(std::FILE* f=std::fopen(path,"w")) {
        std::fprintf(f,"custom 1\nroute 0 1 2 13 4 5 6 7 8 9 10 11 12 3 14 15\n");std::fclose(f);
    }
    controls::Initialize(path,vita);
    assert(!controls::Enabled() && controls::CurrentRoute()==controls::IdentityRoute());
    std::remove(path);
    std::puts("custom controls: ok");
    return 0;
}
