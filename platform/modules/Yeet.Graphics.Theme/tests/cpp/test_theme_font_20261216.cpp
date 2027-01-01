// test_theme_font_20261216.cpp — the theme's default font, and top-level entries that
// are not roles.
//
// What was wrong: a theme's `fontPath` was parsed and never used, there was no way to
// name a font for the whole program, and a top-level entry with a plain value — a note
// such as "_font_note": "…" — was read as a role whose "properties" were the NEXT role,
// which then silently lost its style.

#include <catch2/catch_all.hpp>
#include "yeet_graphics_theme.h"
#include <cstdio>
#include <fstream>
#include <string>
#include <unistd.h>

using namespace ::Yeet::Graphics::Theme;

namespace {
// resolveFontPath only asks whether a file is there, so any file will do for a "font".
struct FakeFonts {
    std::string dir, regular, bold;
    FakeFonts() {
        char tmpl[] = "/tmp/yeet_theme_font_XXXXXX";
        dir = ::mkdtemp(tmpl);
        regular = dir + "/Proof.ttf"; bold = dir + "/Proof-Bold.ttf";
        std::ofstream(regular) << "x"; std::ofstream(bold) << "x";
    }
    ~FakeFonts() { ::unlink(regular.c_str()); ::unlink(bold.c_str()); ::rmdir(dir.c_str()); ThemeRegistry::clearStyles(); }
};
}  // namespace

TEST_CASE("Theme font: a top-level note does not swallow the role after it", "[theme][font]") {
    ThemeRegistry reg;
    reg.loadFromString(R"({ "_font_note": "a note, not a role",
                            "label":  { "fontSize": 17 },
                            "version": 3,
                            "button": { "fontSize": 21 },
                            "flag": true,
                            "panel":  { "fontSize": 9 } })");
    CHECK(reg.styleFor("label").fontSize == 17);      // was the default: the note took it
    CHECK(reg.styleFor("button").fontSize == 21);
    CHECK(reg.styleFor("panel").fontSize == 9);
    CHECK_FALSE(reg.hasRole("_font_note"));
    CHECK_FALSE(reg.hasRole("version"));
    CHECK_FALSE(reg.hasRole("flag"));
}

TEST_CASE("Theme font: a note holding braces, quotes and commas is passed over whole", "[theme][font]") {
    ThemeRegistry reg;
    reg.loadFromString(R"({ "_note": "looks like { \"a\": 1 }, but is text", "label": { "fontSize": 17 } })");
    CHECK(reg.styleFor("label").fontSize == 17);
    CHECK_FALSE(reg.hasRole("_note"));
}

TEST_CASE("Theme font: \"defaultFont\" sets the default, and the next theme replaces it", "[theme][font]") {
    FakeFonts f;
    ThemeRegistry::instance().loadFromString("{ \"defaultFont\": \"" + f.regular + "\", \"label\": { \"fontSize\": 17 } }");
    CHECK(ThemeRegistry::defaultFont() == f.regular);
    CHECK(ThemeRegistry::instance().styleFor("label").fontSize == 17);
    CHECK_FALSE(ThemeRegistry::instance().hasRole("defaultFont"));
    CHECK(resolveFontPath("", 400) == f.regular);                 // what every text call asks
    CHECK(resolveFontPath("", 700) == f.bold);                    // bold: the -Bold sibling
    CHECK(resolveFontPath("/some/other.ttf", 400) == "/some/other.ttf");   // a role's own font still wins
    ThemeRegistry::instance().loadFromString(R"({ "label": { "fontSize": 12 } })");
    CHECK(ThemeRegistry::defaultFont().empty());                  // roles are replaced by a load; so is this
    CHECK(resolveFontPath("", 400).empty());
}

TEST_CASE("Theme font: \"defaultFont\" may be a $token", "[theme][font]") {
    FakeFonts f;
    ThemeRegistry::instance().loadFromString("{ \"$tokens\": { \"ui\": \"" + f.regular + "\" }, \"defaultFont\": \"$ui\", \"label\": { \"fontSize\": 17 } }");
    CHECK(ThemeRegistry::defaultFont() == f.regular);
}

TEST_CASE("Theme font: setDefaultFont, and clearStyles puts the built-in font back", "[theme][font]") {
    FakeFonts f;
    ThemeRegistry::setDefaultFont(f.regular);
    CHECK(ThemeRegistry::defaultFont() == f.regular);
    CHECK(resolveFontPath("", 400) == f.regular);
    ThemeRegistry::clearStyles();
    CHECK(ThemeRegistry::defaultFont().empty());
}

TEST_CASE("Theme font: a default that is not a file on this machine is not used", "[theme][font]") {
    ThemeRegistry::setDefaultFont("/no/such/dir/Nope.ttf");
    CHECK(resolveFontPath("", 400).empty());                      // "" = the built-in list
    CHECK(resolveFontPath("", 700).empty());
    ThemeRegistry::clearStyles();
}

TEST_CASE("Theme font: a theme opened for editing does not change the running app's font", "[theme][font]") {
    FakeFonts f;
    ThemeRegistry::setDefaultFont(f.regular);
    ThemeRegistry::editing().loadFromString(R"({ "defaultFont": "/elsewhere/Other.ttf", "draft": { "fontSize": 30 } })");
    CHECK(ThemeRegistry::defaultFont() == f.regular);
    ThemeRegistry::editing().loadFromString(R"({ "draft": { "fontSize": 30 } })");
    CHECK(ThemeRegistry::defaultFont() == f.regular);
    ThemeRegistry scratch; scratch.loadFromString(R"({ "defaultFont": "/elsewhere/Other.ttf" })");
    CHECK(ThemeRegistry::defaultFont() == f.regular);
    ThemeRegistry::editing().clearOwnStyles();
}

TEST_CASE("Theme font: strict mode takes \"defaultFont\", and still refuses other top-level values", "[theme][font]") {
    FakeFonts f;
    const std::string good = "{ \"defaultFont\": \"" + f.regular + "\", \"label\": { \"fontSize\": 17 } }";
    CHECK(ThemeRegistry::problemsIn(good).empty());
    CHECK(ThemeRegistry::defaultFont().empty());                  // asking about a theme loads nothing
    CHECK_FALSE(ThemeRegistry::problemsIn(R"({ "defaultFont": 12, "label": { "fontSize": 17 } })").empty());
    CHECK_FALSE(ThemeRegistry::problemsIn(R"({ "defaultFont": { "a": 1 } })").empty());
    CHECK_FALSE(ThemeRegistry::problemsIn(R"({ "_font_note": "strict: a role must be an object", "label": { "fontSize": 17 } })").empty());
    ThemeRegistry::setStrict(true);
    bool raised = false;
    try { ThemeRegistry::instance().loadFromString(good); } catch (...) { raised = true; }
    ThemeRegistry::setStrict(false);
    CHECK_FALSE(raised);
    CHECK(ThemeRegistry::defaultFont() == f.regular);
}
