// test_ui_frame.cpp — Catch2 tests for the pure per-frame scheduler
// (yeet_graphics_ui_frame.h). Header-only, display-free, no Blend2D/XCB: this
// is the Phase-2 (T5) characterization gate for Window::run()'s timer /
// scroll-momentum / tooltip scheduling, so the loop-unification refactor can be
// verified against a test instead of re-derived.

#include <catch2/catch_all.hpp>
#include "yeet_graphics_ui_frame.h"

#include <cstdint>

using namespace ::Yeet::Graphics::UI::frame;

TEST_CASE("decide_frame — timers feed next_wake and report when due") {
    SECTION("a running timer not yet due contributes its next_ms") {
        auto d = decide_frame(1000, {{true, 1050, 50}}, INT64_MAX, false, false, 0, 0);
        REQUIRE(d.due_timers.empty());
        REQUIRE_FALSE(d.momentum_due);
        REQUIRE_FALSE(d.tooltip_due);
        REQUIRE(d.next_wake == 1050);
    }
    SECTION("a running timer past its deadline is due; next_wake uses the post-reset time") {
        auto d = decide_frame(1000, {{true, 990, 50}}, INT64_MAX, false, false, 0, 0);
        REQUIRE(d.due_timers.size() == 1);
        REQUIRE(d.due_timers[0] == 0);
        REQUIRE(d.next_wake == 1050);   // now + interval
    }
    SECTION("a stopped timer still contributes now+interval (matches run())") {
        auto d = decide_frame(1000, {{false, 0, 200}}, INT64_MAX, false, false, 0, 0);
        REQUIRE(d.due_timers.empty());
        REQUIRE(d.next_wake == 1200);
    }
    SECTION("next_wake is the minimum across several timers") {
        auto d = decide_frame(1000, {{true, 1300, 50}, {true, 1100, 50}, {false, 0, 999}},
                              INT64_MAX, false, false, 0, 0);
        REQUIRE(d.next_wake == 1100);
    }
}

TEST_CASE("decide_frame — scroll momentum cadence") {
    SECTION("momentum due when now >= momentum_next; contributes now+16") {
        auto d = decide_frame(1000, {}, 1000, false, false, 0, 0);
        REQUIRE(d.momentum_due);
        REQUIRE(d.next_wake == 1016);
    }
    SECTION("momentum NOT due contributes nothing to next_wake (preserved quirk)") {
        auto d = decide_frame(1000, {}, 1010, false, false, 0, 0);
        REQUIRE_FALSE(d.momentum_due);
        REQUIRE(d.next_wake == INT64_MAX);
    }
}

TEST_CASE("decide_frame — tooltip delay") {
    SECTION("pending, delay not elapsed: not due, contributes the deadline") {
        auto d = decide_frame(1000, {}, INT64_MAX, true, false, 900, 250);
        REQUIRE_FALSE(d.tooltip_due);
        REQUIRE(d.next_wake == 1150);   // 900 + 250
    }
    SECTION("pending, delay elapsed: due") {
        auto d = decide_frame(1200, {}, INT64_MAX, true, false, 900, 250);
        REQUIRE(d.tooltip_due);
    }
    SECTION("already visible: ignored") {
        auto d = decide_frame(2000, {}, INT64_MAX, true, true, 900, 250);
        REQUIRE_FALSE(d.tooltip_due);
        REQUIRE(d.next_wake == INT64_MAX);
    }
}

TEST_CASE("decide_frame — combined: due timer + momentum + pending tooltip pick the min deadline") {
    // timer due -> reset to 1050; momentum due -> 1016; tooltip 980+30=1010 (> now, not due)
    auto d = decide_frame(1000, {{true, 990, 50}}, 1000, true, false, 980, 30);
    REQUIRE(d.due_timers.size() == 1);
    REQUIRE(d.momentum_due);
    REQUIRE_FALSE(d.tooltip_due);
    REQUIRE(d.next_wake == 1010);   // min(1050, 1016, 1010)
}
