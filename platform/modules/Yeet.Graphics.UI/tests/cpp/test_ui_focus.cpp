// test_ui_focus.cpp — invariants of the window focus authority (IFocusManager).
//
// Two pre-existing regressions, both invisible to state-only tests and to any
// test that renders through an always-repaint path (see the focus-fix handoff):
//
//   1. setFocus(w) must leave w focused — even when called again while the focus
//      owner has gone STALE (the authority still owns w, but w->_focused was
//      cleared by some other path). The old `if (cur == w) return;` made the
//      repeat a silent no-op. Symptom: the first Ctrl+F focuses the search field,
//      none after it do.
//
//   2. A focus change must mark the frame dirty. _redraw() early-exits when
//      nothing is dirty, so a focus change that dirties nothing paints no border
//      until the next event dirties the tree. Symptom: the field only focuses
//      VISUALLY after an arrow key (that keystroke dirties the field).
//
// Both are pure focus-authority state invariants — white-box, no rendering. A
// headless Window is created only because that is what installs the global
// focus manager (_yeet_focus_manager) that TextInput::setFocus() routes through.

#include <catch2/catch_all.hpp>
#include "yeet_graphics_ui_headless.h"

#include <memory>

using namespace ::Yeet::Graphics::UI;

TEST_CASE("setFocus re-asserts focus when the owner is stale (repeat setFocus)", "[ui][focus]") {
    auto win   = Window::create("", 64, 64);   // installs the global focus manager
    auto field = ::std::make_shared<TextInput>();

    field->setFocus();
    REQUIRE(field->isFocused());                // first focus works

    // The desync the bug relies on: w loses _focused via a path that does NOT
    // clear the focus owner, so the authority still "owns" a now-unfocused w.
    field->_focused = false;

    field->setFocus();                          // must RE-ASSERT, not no-op on cur == w
    REQUIRE(field->isFocused());                // regression: was false under the old code
}

TEST_CASE("a focus change marks the frame dirty so the border repaints", "[ui][focus]") {
    auto win   = Window::create("", 64, 64);
    auto field = ::std::make_shared<TextInput>();

    win->_bg_dirty = false;                     // pretend the frame was just painted
    field->setFocus();                          // a real focus change (unfocused -> focused)
    REQUIRE(win->_bg_dirty);                     // must have re-dirtied; was false under the old code

    // A genuinely-redundant setFocus (same target, already focused) must NOT force
    // a repaint — the anti-churn intent of the original `cur == w` short-circuit.
    win->_bg_dirty = false;
    field->setFocus();
    REQUIRE_FALSE(win->_bg_dirty);
}
