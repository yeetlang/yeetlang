// test_theme.cpp — C++ unit tests for the Theme module (yeet_graphics_theme.h/.cpp)
//
// Covers ComponentStyle (the flat style value object every widget resolves to)
// and ThemeRegistry (the JSON theme parser + role lookup). Every styled widget
// in a Yeet program ends up reading a ComponentStyle produced by these methods,
// so the cascade rules here — defaults, setters, shorthand expansion, $tokens
// resolution, and extends inheritance — underpin all theming.
//
// This mirrors the Yeet-level ThemeRegistry coverage from a second angle: the
// Yeet suites exercise the manifest/transpiler routing into these methods, while
// these tests pin the C++ behaviour directly, so a divergence localises the fault.
//
// Most tests use a local ThemeRegistry instance for isolation; the singleton
// surface (instance/editing/clearStyles) is exercised explicitly with a reset.

#include <catch2/catch_all.hpp>
#include "yeet_graphics_theme.h"

using namespace ::Yeet::Core;
using namespace ::Yeet::Graphics::Theme;

// ── ComponentStyle ────────────────────────────────────────────────────────────

TEST_CASE("ComponentStyle — default values", "[theme]") {
    ComponentStyle cs;
    REQUIRE(cs.backgroundColor == "#2d3748");
    REQUIRE(cs.textColor       == "#e2e8f0");
    REQUIRE(cs.accentColor     == "#4299e1");
    REQUIRE(cs.fontSize        == 14);
    REQUIRE(cs.paddingTop      == 8);
    REQUIRE(cs.paddingLeft     == 12);
    REQUIRE(cs.borderWidth     == 0);
    REQUIRE(cs.borderRadiusTL  == 4);
    REQUIRE(cs.maxWidth        == 99999);
}

TEST_CASE("ComponentStyle — individual setters", "[theme]") {
    ComponentStyle cs;
    cs.setBackgroundColor("#112233");
    cs.setTextColor("#ffffff");
    cs.setFontSize(22);
    cs.setBorderWidth(3);
    cs.setBorderColor("#abcabc");

    REQUIRE(cs.backgroundColor == "#112233");
    REQUIRE(cs.textColor       == "#ffffff");
    REQUIRE(cs.fontSize        == 22);
    REQUIRE(cs.borderWidth     == 3);
    REQUIRE(cs.borderColor     == "#abcabc");
}

TEST_CASE("ComponentStyle — setBorderRadius sets all four corners", "[theme]") {
    ComponentStyle cs;
    cs.setBorderRadius(9);
    REQUIRE(cs.borderRadiusTL == 9);
    REQUIRE(cs.borderRadiusTR == 9);
    REQUIRE(cs.borderRadiusBL == 9);
    REQUIRE(cs.borderRadiusBR == 9);
}

TEST_CASE("ComponentStyle — setPadding sets all four sides", "[theme]") {
    ComponentStyle cs;
    cs.setPadding(10);
    REQUIRE(cs.paddingTop    == 10);
    REQUIRE(cs.paddingRight  == 10);
    REQUIRE(cs.paddingBottom == 10);
    REQUIRE(cs.paddingLeft   == 10);
}

TEST_CASE("ComponentStyle — setPaddingH and setPaddingV target their axes", "[theme]") {
    ComponentStyle cs;
    cs.setPaddingH(5);
    cs.setPaddingV(7);
    REQUIRE(cs.paddingLeft   == 5);
    REQUIRE(cs.paddingRight  == 5);
    REQUIRE(cs.paddingTop    == 7);
    REQUIRE(cs.paddingBottom == 7);
}

TEST_CASE("ComponentStyle — isSet reflects the presence set", "[theme]") {
    ComponentStyle cs;
    REQUIRE_FALSE(cs.isSet("backgroundColor"));
    cs._setKeys.insert("backgroundColor");
    REQUIRE(cs.isSet("backgroundColor"));
    REQUIRE_FALSE(cs.isSet("textColor"));
}

// ── ThemeRegistry: parse + lookup ─────────────────────────────────────────────

TEST_CASE("ThemeRegistry — hasRole true for loaded, false for missing", "[theme]") {
    ThemeRegistry reg;
    reg.loadFromString("{\"btn\":{\"backgroundColor\":\"#111111\"}}");
    REQUIRE(reg.hasRole("btn"));
    REQUIRE_FALSE(reg.hasRole("missing"));
}

TEST_CASE("ThemeRegistry — styleFor parses string and numeric props", "[theme]") {
    ThemeRegistry reg;
    reg.loadFromString("{\"btn\":{\"backgroundColor\":\"#101010\",\"fontSize\":20,\"borderWidth\":2}}");
    ComponentStyle cs = reg.styleFor("btn");
    REQUIRE(cs.backgroundColor == "#101010");
    REQUIRE(cs.fontSize        == 20);
    REQUIRE(cs.borderWidth     == 2);
}

TEST_CASE("ThemeRegistry — styleFor on a missing role returns defaults", "[theme]") {
    ThemeRegistry reg;
    reg.loadFromString("{\"btn\":{\"backgroundColor\":\"#101010\"}}");
    ComponentStyle cs = reg.styleFor("nope");
    REQUIRE(cs.backgroundColor == "#2d3748");  // default, not the btn value
    REQUIRE(cs.fontSize        == 14);
}

TEST_CASE("ThemeRegistry — shorthand padding expands to all sides and presence set", "[theme]") {
    ThemeRegistry reg;
    reg.loadFromString("{\"card\":{\"padding\":16}}");
    ComponentStyle cs = reg.styleFor("card");
    REQUIRE(cs.paddingTop    == 16);
    REQUIRE(cs.paddingRight  == 16);
    REQUIRE(cs.paddingBottom == 16);
    REQUIRE(cs.paddingLeft   == 16);
    // shorthand records the constituent fields, not the shorthand key
    REQUIRE(cs.isSet("paddingTop"));
    REQUIRE(cs.isSet("paddingLeft"));
    REQUIRE_FALSE(cs.isSet("padding"));
}

TEST_CASE("ThemeRegistry — shorthand borderRadius expands to all corners", "[theme]") {
    ThemeRegistry reg;
    reg.loadFromString("{\"card\":{\"borderRadius\":12}}");
    ComponentStyle cs = reg.styleFor("card");
    REQUIRE(cs.borderRadiusTL == 12);
    REQUIRE(cs.borderRadiusTR == 12);
    REQUIRE(cs.borderRadiusBL == 12);
    REQUIRE(cs.borderRadiusBR == 12);
    REQUIRE(cs.isSet("borderRadiusTL"));
    REQUIRE(cs.isSet("borderRadiusBR"));
}

TEST_CASE("ThemeRegistry — extends inherits parent props and child overrides", "[theme]") {
    ThemeRegistry reg;
    reg.loadFromString(
        "{\"base\":{\"backgroundColor\":\"#111111\",\"fontSize\":20},"
        "\"btn\":{\"extends\":\"base\",\"fontSize\":30}}");
    ComponentStyle cs = reg.styleFor("btn");
    REQUIRE(cs.backgroundColor == "#111111");  // inherited from base
    REQUIRE(cs.fontSize        == 30);         // overridden by child
}

TEST_CASE("ThemeRegistry — $tokens references resolve in props", "[theme]") {
    ThemeRegistry reg;
    reg.loadFromString(
        "{\"$tokens\":{\"accent\":\"#abcdef\"},"
        "\"btn\":{\"backgroundColor\":\"$accent\"}}");
    ComponentStyle cs = reg.styleFor("btn");
    REQUIRE(cs.backgroundColor == "#abcdef");
}

TEST_CASE("ThemeRegistry — overflowing numeric is dropped, not thrown", "[theme]") {
    ThemeRegistry reg;
    // 99999999999999999999 overflows int64 -> stoll throws -> guarded -> key unset
    REQUIRE_NOTHROW(reg.loadFromString(
        "{\"btn\":{\"fontSize\":99999999999999999999,\"borderWidth\":2}}"));
    ComponentStyle cs = reg.styleFor("btn");
    REQUIRE(cs.fontSize    == 14);  // left at default
    REQUIRE_FALSE(cs.isSet("fontSize"));
    REQUIRE(cs.borderWidth == 2);   // the load continued past the bad value
}

TEST_CASE("ThemeRegistry — an extends cycle does not hang", "[theme]") {
    ThemeRegistry reg;
    // a -> b -> a; the visiting guard must break the cycle and still materialise both
    REQUIRE_NOTHROW(reg.loadFromString(
        "{\"a\":{\"extends\":\"b\",\"fontSize\":10},"
        "\"b\":{\"extends\":\"a\",\"fontSize\":20}}"));
    REQUIRE(reg.hasRole("a"));
    REQUIRE(reg.hasRole("b"));
}

TEST_CASE("ThemeRegistry — empty and malformed input do not crash", "[theme]") {
    ThemeRegistry reg;
    REQUIRE_NOTHROW(reg.loadFromString(""));
    REQUIRE_NOTHROW(reg.loadFromString("{ this is not valid json ]["));
    REQUIRE_FALSE(reg.hasRole("anything"));
}

// ── ThemeRegistry: singleton surface ──────────────────────────────────────────

TEST_CASE("ThemeRegistry — clearStyles empties the shared registry", "[theme]") {
    ThemeRegistry::instance().loadFromString("{\"x\":{\"backgroundColor\":\"#010101\"}}");
    REQUIRE(ThemeRegistry::instance().hasRole("x"));
    ThemeRegistry::clearStyles();
    REQUIRE_FALSE(ThemeRegistry::instance().hasRole("x"));
}

TEST_CASE("ThemeRegistry — instance and editing registries are independent", "[theme]") {
    ThemeRegistry::clearStyles();                 // clear instance()
    ThemeRegistry::editing()._styles.clear();     // clear editing()
    ThemeRegistry::editing().loadFromString("{\"only_editing\":{\"fontSize\":18}}");
    REQUIRE(ThemeRegistry::editing().hasRole("only_editing"));
    REQUIRE_FALSE(ThemeRegistry::instance().hasRole("only_editing"));
}

TEST_CASE("ThemeRegistry — loadFromFile on a missing path is a no-op", "[theme]") {
    ThemeRegistry reg;
    REQUIRE_NOTHROW(reg.loadFromFile("/no/such/theme/file.json"));
    REQUIRE_FALSE(reg.hasRole("anything"));
}

// ── TEXT-1: font-weight ───────────────────────────────────────────────────────

TEST_CASE("ComponentStyle default font weight is normal (400)", "[theme][fontweight]") {
    ComponentStyle cs;
    REQUIRE(cs.fontWeight == 400);
    cs.setFontWeight(700);
    REQUIRE(cs.fontWeight == 700);
}

TEST_CASE("fontWeight flows through the theme cascade", "[theme][fontweight]") {
    ThemeRegistry reg;
    reg.loadFromString("{\"heading\":{\"fontSize\":20,\"fontWeight\":700},\"body\":{\"fontSize\":14}}");
    auto heading = reg.styleFor("heading");
    auto body    = reg.styleFor("body");
    REQUIRE(heading.fontWeight == 700);          // explicitly set bold
    REQUIRE(heading.fontSize == 20);
    REQUIRE(body.fontWeight == 400);             // unset -> default normal
}

TEST_CASE("fontWeightIsBold uses a 600 threshold", "[theme][fontweight]") {
    REQUIRE_FALSE(fontWeightIsBold(400));
    REQUIRE_FALSE(fontWeightIsBold(500));
    REQUIRE(fontWeightIsBold(600));
    REQUIRE(fontWeightIsBold(700));
}

TEST_CASE("defaultFontCandidates: bold list is offered first then degrades to regular", "[theme][fontweight]") {
    auto reg  = defaultFontCandidates(false);
    auto bold = defaultFontCandidates(true);
    REQUIRE_FALSE(reg.empty());
    REQUIRE(bold.size() > reg.size());                       // bold files prepended to regular
    REQUIRE(bold.front().find("Bold") != std::string::npos); // first candidate is a bold face
    REQUIRE(bold.back() == reg.back());                      // ends with the regular fallbacks
}

TEST_CASE("resolveFontPath: regular weight leaves the path untouched", "[theme][fontweight]") {
    REQUIRE(resolveFontPath("", 400) == "");
    REQUIRE(resolveFontPath("/x/Custom-Regular.ttf", 400) == "/x/Custom-Regular.ttf");
    REQUIRE(resolveFontPath("", 700) == "");                 // bold default deferred to candidates()
}

TEST_CASE("resolveFontPath: bold weight picks an existing bold sibling", "[theme][fontweight]") {
    // LiberationMono-Regular.ttf / -Bold.ttf are both present in the test image.
    const std::string reg = "/usr/share/fonts/truetype/liberation/LiberationMono-Regular.ttf";
    const std::string bold = "/usr/share/fonts/truetype/liberation/LiberationMono-Bold.ttf";
    if (::access(reg.c_str(), 0) == 0 && ::access(bold.c_str(), 0) == 0) {
        REQUIRE(resolveFontPath(reg, 700) == bold);
    } else {
        WARN("liberation fonts absent — skipping bold-sibling check");
    }
    // No bold sibling on disk -> graceful fallback to the given file.
    REQUIRE(resolveFontPath("/no/such/Ghost-Regular.ttf", 700) == "/no/such/Ghost-Regular.ttf");
}

// ── TEXT-1 generalized: italic + bold×italic variant resolution ───────────────

TEST_CASE("resolveFontPath: italic and bold-italic pick the right variant files", "[theme][fontweight][italic]") {
    const std::string base = "/usr/share/fonts/truetype/liberation/LiberationMono-Regular.ttf";
    const std::string ital = "/usr/share/fonts/truetype/liberation/LiberationMono-Italic.ttf";
    const std::string bi   = "/usr/share/fonts/truetype/liberation/LiberationMono-BoldItalic.ttf";
    if (::access(base.c_str(), 0) == 0 && ::access(ital.c_str(), 0) == 0 && ::access(bi.c_str(), 0) == 0) {
        REQUIRE(resolveFontPath(base, 400, true) == ital);   // italic
        REQUIRE(resolveFontPath(base, 700, true) == bi);     // bold + italic
        REQUIRE(resolveFontPath(base, 400, false) == base);  // upright regular unchanged
    } else {
        WARN("liberation italic faces absent — skipping variant check");
    }
    // No variant on disk -> graceful fallback to the given file.
    REQUIRE(resolveFontPath("/no/such/Ghost-Regular.ttf", 700, true) == "/no/such/Ghost-Regular.ttf");
}

TEST_CASE("defaultFontCandidates: italic/bold-italic lists prepend the styled faces", "[theme][fontweight][italic]") {
    auto reg = defaultFontCandidates(false, false);
    auto it  = defaultFontCandidates(false, true);
    auto bi  = defaultFontCandidates(true,  true);
    REQUIRE(it.size()  > reg.size());
    REQUIRE(bi.size()  > reg.size());
    REQUIRE((it.front().find("Italic") != std::string::npos || it.front().find("Oblique") != std::string::npos));
    REQUIRE((bi.front().find("BoldItalic") != std::string::npos || bi.front().find("BoldOblique") != std::string::npos));
    REQUIRE(it.back() == reg.back());   // both degrade to the regular fallbacks
    REQUIRE(bi.back() == reg.back());
}
