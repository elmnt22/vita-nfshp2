#pragma once

// Port addition: the "Custom" controller configuration.
//
// Custom is the first retail preset of the pad type (A) with its buttons
// re-routed. The route is a table "physical button -> logical PS2 button"
// applied to port 0 while driving only, so menus and the pause screen keep
// their retail buttons. It is stored in its own file, never in the game save.

#include "indep/inc/CarDriver.hpp"

#include <array>
#include <cstdint>

namespace hp2::controls {
using platform::Ps2Button;

constexpr std::int8_t Unbound=-1;
using Route=std::array<std::int8_t,16>; // index: physical Ps2Button, value: logical or Unbound

// Host setup. The path is the settings file; it is loaded immediately.
void Initialize(const char* path,std::uint16_t physicalButtons);
std::uint16_t PhysicalButtons() noexcept;

// Custom selection and its route.
bool Enabled() noexcept;
void SetEnabled(bool enabled) noexcept;
const Route& CurrentRoute() noexcept;
void SetRoute(const Route& route) noexcept;
Route IdentityRoute() noexcept;
bool Save();

// Binding helpers. The physical button that produces a logical one, or -1.
int PhysicalFor(const Route& route,Ps2Button logical) noexcept;
// Routes physical to logical. The physical button that used to produce
// logical (if any) takes over physical's previous target (a swap).
void Bind(Route& route,Ps2Button logical,Ps2Button physical) noexcept;

// BUTTONSOUT help-glyph codes (128 + authored index) <-> PS2 buttons.
bool ButtonFromGlyph(std::uint32_t code,Ps2Button& button) noexcept;
std::uint32_t GlyphFor(Ps2Button button) noexcept;
// A retail glyph code shown for Custom: the physical button that now
// produces it, 0 when nothing does. Non-button glyphs (sticks) pass through.
std::uint32_t CustomGlyph(const Route& route,std::uint32_t code) noexcept;

// Driving state (set by the game each input step) and raw capture input.
void SetDriving(bool driving) noexcept;
bool Driving() noexcept;
std::uint16_t RawHeld() noexcept;

// Host input hook for port 0: records the raw buttons for capture and, when
// Custom is enabled and the player is driving, re-routes them.
void Apply(platform::ControllerState& state) noexcept;
}
