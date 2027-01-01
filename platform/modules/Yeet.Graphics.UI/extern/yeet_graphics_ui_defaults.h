// yeet_graphics_ui_defaults.h — the toolkit's default appearance, in one place.
//
// WHY THIS EXISTS
//
// Before this, an unthemed widget's appearance came from three unrelated
// sources: Style's member initialisers, the Style::raised()/dark()/flat()
// presets, and a scatter of literals in widget render methods. Between them
// they used 62 distinct colour values with no relationship to each other —
// a warm orange accent in one widget, a blue in another, a pink in a third.
// The result wasn't ugly by design, it was simply incoherent.
//
// HOW IT INTERACTS WITH THEMES
//
// It doesn't override them, and structurally cannot. UIElement's cascade is:
//
//     style = _base_style;            // these defaults
//     ...apply the role's keys...     // the theme, applied second
//
// So a theme that declares a property still wins. These values only decide
// what a property looks like when NO theme has spoken for it. Applying a
// theme is unaffected; only the unthemed baseline moves.
//
// Deliberately NOT wired here: the ~28 `x.empty() ? "#literal"` fallbacks in
// widget render methods. Those fire when a property is EMPTY, and a theme can
// set a property empty on purpose — `borderColor: "none"` is how a tab gets
// its open bottom. Repointing them at these defaults would paint a border
// where a theme explicitly asked for none. That needs its own decision.
//
// CONFIGURING
//
// uiDefaults() returns a mutable reference. Set fields before building any UI;
// widgets constructed earlier keep the values they were built with, the same
// caveat that applies to themes.
//
//     ::Yeet::Graphics::UI::uiDefaults().defaultAccent = "#c8541a";
//
// The field layout mirrors the palette structure used by theme files, so a
// utility that reads a theme and emits a UIDefaults initialiser is a small
// script whenever it's wanted.
// SPDX-License-Identifier: GPL-3.0-or-later WITH Yeet-Runtime-Library-Exception-1.0
// Part of the Yeet Runtime Library: GPLv3 with the Yeet Runtime Library Exception
// (LICENSE.RUNTIME-EXCEPTION at the repository root). A program built with Yeet may
// include this code and be distributed under terms of its author's choice.

#pragma once
#include <string>
#include <cstdint>

namespace Yeet::Graphics::UI {

struct UIDefaults {
    // ── Seeds for Style's member initialisers ────────────────────────────
    //
    // Each of these IS one specific Style field's default, and is now named
    // after the field it seeds.
    //
    // They were previously named for elevation and emphasis -- `surface`,
    // `sunken`, `textBright`, `accentDown`. That vocabulary described a
    // different axis than the one they actually control: `sunken` seeded
    // disabledColor, `textBright` seeded hoverTextColor, `accentDown` seeded
    // activeColor. Anyone reading the name instead of tracing the wiring got
    // a confident and wrong answer, so the names now follow the wiring.
    ::std::string defaultBackground   = "#4a4a4a";  // -> Style::backgroundColor
    ::std::string defaultHover        = "#a5a5a5";  // -> Style::hoverColor
    ::std::string defaultActive       = "#3a5f96";  // -> Style::activeColor
    ::std::string defaultDisabled     = "#6b6b6b";  // -> Style::disabledColor
    ::std::string defaultText         = "#d8d8d8";  // -> Style::textColor
    ::std::string defaultHoverText    = "#ffffff";  // -> Style::hoverTextColor
    ::std::string defaultDisabledText = "#7a7a7a";  // -> Style::disabledTextColor
    ::std::string defaultAccent       = "#4772b3";  // -> Style::accentColor
    int64_t       fontSize            = 14;         // -> Style::fontSize
    int64_t       fontWeight          = 400;        // -> Style::fontWeight
    int64_t       padding             = 8;          // -> Style::padding

    // ── Read by the Style preset factories, not by member initialisers ───
    //
    // Style::dark(), Style::raised() and Style::flat() bind
    // `const UIDefaults& d` and read these through it, as do a couple of
    // widget-local default builders. Deliberately NOT named `default*`:
    // they do not seed a Style field of the same name, and giving them the
    // prefix would repeat the exact naming lie this rename removed.
    //
    // Note `radius` and `borderWidth` in particular. Style::borderRadius and
    // Style::borderWidth both hardcode 0 as their member initialiser, which
    // pairs with borderColor = "" meaning "no border" -- so the plain
    // baseline has neither. These values are what the RAISED and FLAT
    // presets opt into. That is why they look unused from the member
    // initialiser list and are not.
    ::std::string bg       = "#3c3c3c";  // dark()/flat() background, menu surfaces
    ::std::string raised   = "#949494";  // raised() background + gradient bottom
    ::std::string border   = "#2f2f2f";  // preset borders; Divider empty-fallback
    ::std::string onAccent = "#ffffff";  // text on an accent-filled row
    ::std::string onRaised = "#000000";  // text on raised(), which sits lighter
    int64_t       radius      = 4;       // raised()/flat() borderRadius
    int64_t       borderWidth = 1;       // dark()/raised() borderWidth

    // ── Genuinely unread ─────────────────────────────────────────────────
    //
    // Nothing reads these two, by either route. Style has no accentHoverColor
    // and no secondary-text field, so there is nowhere for them to land
    // without ADDING Style fields -- and with them every widget, every theme,
    // and the style_coverage budget. Left in place as a record of intent.
    //
    // If you are auditing this struct: grep for BOTH `uiDefaults().x` and
    // `d.x`. Checking only the former reports seven dead fields instead of
    // two, because the preset factories all go through the alias.
    ::std::string accentHover = "#5680c2";
    ::std::string textDim     = "#b0b0b0";
};

// Function-local static: initialised on first use, so there is no dependency
// on static initialisation order between this and ThemeRegistry.
inline UIDefaults& uiDefaults() {
    static UIDefaults d;
    return d;
}

}  // namespace Yeet::Graphics::UI
