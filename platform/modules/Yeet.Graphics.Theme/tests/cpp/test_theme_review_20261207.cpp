// test_theme_review_20261207.cpp — regression tests for the review of
// Yeet.Graphics.Theme.

#include <catch2/catch_all.hpp>
#include "yeet_graphics_theme.h"
#include <chrono>
#include <cstdio>
#include <map>
#include <random>
#include <set>
#include <string>
#include <vector>
#include <unistd.h>

using namespace ::Yeet::Graphics::Theme;

TEST_CASE("Theme TH-1: clearing the editing registry leaves the live one alone", "[theme][review]") {
    ThemeRegistry::instance().loadFromString(R"({"button": {"fontSize": 20}})");
    ThemeRegistry::editing().loadFromString(R"({"draft": {"fontSize": 30}})");
    // what [ThemeRegistry loadEditingFromFile:] does first (it used to call the static
    // clearStyles on the editing registry — which clears the LIVE one)
    ThemeRegistry::editing().clearOwnStyles();
    CHECK(ThemeRegistry::instance().hasRole("button"));          // was gone
    CHECK(ThemeRegistry::instance().styleFor("button").fontSize == 20);
    CHECK_FALSE(ThemeRegistry::editing().hasRole("draft"));
    ThemeRegistry::clearStyles();
}

TEST_CASE("Theme TH-2: a value of the wrong kind is dropped, not turned into 0", "[theme][review]") {
    ThemeRegistry reg;
    reg.loadFromString(R"({"label": {"fontSize": "big", "padding": true, "borderWidth": null, "margin": "", "shadowBlur": 3}})");
    ComponentStyle cs = reg.styleFor("label");
    CHECK(cs.fontSize == 14);     CHECK_FALSE(cs.isSet("fontSize"));      // was 0, and "set": invisible text
    CHECK(cs.paddingTop == 8);    CHECK_FALSE(cs.isSet("paddingTop"));
    CHECK(cs.borderWidth == 0);   CHECK_FALSE(cs.isSet("borderWidth"));
    CHECK(cs.margin == 0);        CHECK_FALSE(cs.isSet("margin"));
    CHECK(cs.shadowBlur == 3);    CHECK(cs.isSet("shadowBlur"));          // the load went on
    // numbers still read, with a sign or as a quoted number's digits
    reg.loadFromString(R"({"label": {"fontSize": 22, "shadowOffsetX": -4}})");
    CHECK(reg.styleFor("label").fontSize == 22);
    CHECK(reg.styleFor("label").shadowOffsetX == -4);
}

TEST_CASE("Theme TH-3: a long extends chain neither overflows the stack nor takes quadratic time", "[theme][review]") {
    const int n = 200000;                       // overflowed the stack before
    std::string t = "{\"r0\": {\"fontSize\": 9, \"textColor\": \"#010203\"}";
    for (int i = 1; i < n; ++i) t += ",\"r" + std::to_string(i) + "\": {\"extends\": \"r" + std::to_string(i - 1) + "\"}";
    t += "}";
    ThemeRegistry reg;
    auto t0 = std::chrono::steady_clock::now();
    reg.loadFromString(t);
    auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
    CHECK(reg.styleFor("r" + std::to_string(n - 1)).fontSize == 9);
    CHECK(reg.styleFor("r" + std::to_string(n - 1)).textColor == "#010203");
    CHECK(reg.styleFor("r100000").isSet("fontSize"));
    CHECK(ms < 20000);                          // about a second; 3,000 roles alone took that long before
}

TEST_CASE("Theme TH-3: inheritance gives the same styles as the definition, cycles included", "[theme][review]") {
    std::mt19937 rng(20261207);
    for (int round = 0; round < 300; ++round) {
        const int n = 1 + (int)(rng() % 14);
        std::vector<int> parent(n, -1), size(n, 0);
        std::vector<std::string> color(n);
        std::string t = "{";
        for (int i = 0; i < n; ++i) {
            if (rng() % 4) parent[i] = (int)(rng() % (n + 1)) - (rng() % 5 == 0 ? 1 : 0);   // any role (cycles happen), sometimes a missing one
            if (parent[i] >= n) parent[i] = 1000;                                            // a role that does not exist
            if (rng() % 2) size[i] = 10 + i;
            if (rng() % 2) color[i] = "#0000" + std::to_string(10 + i);
            t += std::string(i ? "," : "") + "\"r" + std::to_string(i) + "\": {";
            std::string sep;
            if (parent[i] >= 0) { t += "\"extends\": \"r" + std::to_string(parent[i]) + "\""; sep = ","; }
            if (size[i])        { t += sep + "\"fontSize\": " + std::to_string(size[i]); sep = ","; }
            if (!color[i].empty()) { t += sep + "\"textColor\": \"" + color[i] + "\""; }
            t += "}";
        }
        t += "}";
        ThemeRegistry reg;
        reg.loadFromString(t);
        for (int i = 0; i < n; ++i) {
            // the definition: the role's own chain, followed until it ends or would repeat;
            // the nearest role in it that sets a property wins
            int wantSize = 14; std::string wantColor = "#e2e8f0";
            std::set<int> seen; bool gotSize = false, gotColor = false;
            for (int cur = i; cur >= 0 && cur < n && seen.insert(cur).second; cur = parent[cur]) {
                if (!gotSize && size[cur]) { wantSize = size[cur]; gotSize = true; }
                if (!gotColor && !color[cur].empty()) { wantColor = color[cur]; gotColor = true; }
            }
            ComponentStyle cs = reg.styleFor("r" + std::to_string(i));
            INFO("theme " << t << "  role r" << i);
            REQUIRE(cs.fontSize == wantSize);
            REQUIRE(cs.textColor == wantColor);
            REQUIRE(cs.isSet("fontSize") == gotSize);
        }
    }
}

TEST_CASE("Theme TH-3: many unrelated roles load in linear time", "[theme][review]") {
    std::string t = "{";
    for (int i = 0; i < 60000; ++i) t += std::string(i ? "," : "") + "\"r" + std::to_string(i) + "\": {\"fontSize\": 9}";
    t += "}";
    ThemeRegistry reg;
    auto t0 = std::chrono::steady_clock::now();
    reg.loadFromString(t);
    auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
    CHECK(reg.hasRole("r59999"));
    CHECK(ms < 20000);                          // 165 ms; 3.7 s before
}

TEST_CASE("Theme TH-4: loadFromFile reads a regular file and nothing else", "[theme][review]") {
    const std::string path = "/tmp/_yeet_theme_review_" + std::to_string(::getpid()) + ".json";
    FILE* f = ::fopen(path.c_str(), "w"); REQUIRE(f);
    ::fputs(R"({"button": {"fontSize": 21}})", f); ::fclose(f);
    ThemeRegistry reg;
    reg.loadFromFile(path);
    CHECK(reg.styleFor("button").fontSize == 21);

    ThemeRegistry other;
    REQUIRE_NOTHROW(other.loadFromFile("/tmp"));                                  // was a native std::ios_base::failure
    REQUIRE_NOTHROW(other.loadFromFile("/dev/zero"));                             // was read until memory ran out
    REQUIRE_NOTHROW(other.loadFromFile(path + std::string("\0.txt", 5)));         // loaded the file before the NUL
    CHECK_FALSE(other.hasRole("button"));
    ::unlink(path.c_str());
}

TEST_CASE("Theme: random and broken theme text never crashes the loader", "[theme][review]") {
    std::mt19937 rng(7);
    const std::string pieces[] = {"{", "}", "\"", ":", ",", "\"button\"", "\"extends\"", "\"$tokens\"", "\"$accent\"", "\"fontSize\"",
                                  "12", "-", "\\", "\n", " ", "\"#fff #000\"", "null", "true", "99999999999999999999", "\"padding\"", "[", "]"};
    for (int it = 0; it < 20000; ++it) {
        std::string t;
        int n = (int)(rng() % 40);
        for (int i = 0; i < n; ++i) t += pieces[rng() % 22];
        if (rng() % 5 == 0) t += (char)(rng() % 256);
        ThemeRegistry reg;
        REQUIRE_NOTHROW(reg.loadFromString(t));
        (void)reg.styleFor("button");
    }
}

// ── TH-6: strict mode ─────────────────────────────
namespace { struct StrictOn { StrictOn() { ThemeRegistry::setStrict(true); } ~StrictOn() { ThemeRegistry::setStrict(false); } }; }

TEST_CASE("Theme TH-6: loading is tolerant unless strict mode is turned on", "[theme][review][strict]") {
    REQUIRE_FALSE(ThemeRegistry::isStrict());                     // off by default
    ThemeRegistry reg;
    reg.loadFromString(R"({"a": {"fontSize": 12, "noSuchProperty": 1}})");
    CHECK(reg.styleFor("a").fontSize == 12);                      // the unknown key is passed over
    reg.loadFromFile("/tmp/yeet_no_such_theme_file.json");        // returns
    reg.loadFromString("this is not a theme");                    // returns
    { StrictOn on; CHECK(ThemeRegistry::isStrict()); }
    CHECK_FALSE(ThemeRegistry::isStrict());
}

TEST_CASE("Theme TH-6: strict mode raises for each thing the tolerant loader passes over", "[theme][review][strict]") {
    StrictOn on;
    struct Case { const char* text; const char* says; };
    const Case bad[] = {
        {R"({"a": {"noSuchProperty": 1}})",                         "unknown property \"noSuchProperty\""},
        {R"({"a": {"fontSize": "big"}})",                           "\"fontSize\" takes a number"},
        {R"({"a": {"padding": true}})",                             "\"padding\" takes a number"},
        {R"({"a": {"fontSize": 99999999999999999999999}})",         "not a number that can be read"},
        {R"({"a": {"extends": "ghost", "fontSize": 1}})",           "extends \"ghost\", which is not defined"},
        {R"({"a": {"extends": "b"}, "b": {"extends": "a"}})",       "runs in a circle"},
        {R"({"a": {"textColor": "$nope"}})",                        "the token \"$nope\" is not defined"},
        {"this is not a theme",                                     "a theme must be an object"},
        {"",                                                        "a theme must be an object"},
        {R"({"a": {"fontSize": 12})",                               "a '}' is missing"},
        {R"({"a": {"font": "x)",                                    "a string is not closed"},
        {R"({"a": {"fontSize" 12}})",                               "a ':' was expected"},
        {R"({"a": 12})",                                            "a role must be an object"},
        {R"({"a": {"fontSize": [1, 2]}})",                          "must be a string, a number, true or false"},
        {R"({"a": {"fontSize": twelve}})",                          "is not a string, a number, true or false"},
        {R"({"a": {"fontSize": 12}} trailing)",                     "text after the end of the theme"},
        {R"({"a": {"fontSize": 12} "b": {}})",                      "a ',' or '}' was expected"},
    };
    for (auto& c : bad) {
        INFO(c.text);
        ThemeRegistry reg;
        reg.loadFromString(R"({"keep": {"fontSize": 21}})");       // (valid, loads in strict mode)
        std::string what;
        try { reg.loadFromString(c.text); } catch (const ::Yeet::Core::Exception& e) { what = e.what(); }
        CHECK(what.find("ThemeRegistry (strict)") != std::string::npos);
        CHECK(what.find(c.says) != std::string::npos);
        // a load that raises changes nothing
        CHECK(reg.hasRole("keep"));
        CHECK(reg.styleFor("keep").fontSize == 21);
        CHECK_FALSE(reg.hasRole("a"));
    }
    // the role is named, and so is the line of a syntax problem
    {
        ThemeRegistry reg; std::string what;
        try { reg.loadFromString("{\n  \"button\": {\n    \"colour\": \"#fff\"\n  }\n}"); } catch (const ::Yeet::Core::Exception& e) { what = e.what(); }
        CHECK(what.find("role \"button\": unknown property \"colour\"") != std::string::npos);
        what.clear();
        try { reg.loadFromString("{\n  \"button\": {\n    \"fontSize\" 12\n  }\n}"); } catch (const ::Yeet::Core::Exception& e) { what = e.what(); }
        CHECK(what.find("line 3") != std::string::npos);
        auto all = ThemeRegistry::problemsIn(R"({"a": {"x1": 1, "x2": 2, "fontSize": "big"}})");
        CHECK(all.size() == 3);
        what.clear();
        try { reg.loadFromString(R"({"a": {"x1": 1, "x2": 2, "fontSize": "big"}})"); } catch (const ::Yeet::Core::Exception& e) { what = e.what(); }
        CHECK(what.find("(and 2 more)") != std::string::npos);
    }
    // files
    {
        ThemeRegistry reg; reg.loadFromString(R"({"keep": {"fontSize": 21}})");
        for (const std::string& p : {std::string("/tmp/yeet_no_such_theme_file.json"), std::string("/tmp"), std::string("/dev/zero"), std::string("/tmp/a\0b", 8)}) {
            std::string what;
            try { reg.loadFromFile(p); } catch (const ::Yeet::Core::Exception& e) { what = e.what(); }
            INFO(p);
            CHECK(what.find("loadFromFile (strict)") != std::string::npos);
            CHECK(reg.hasRole("keep"));
            what.clear();
            try { reg.replaceFromFile(p); } catch (const ::Yeet::Core::Exception& e) { what = e.what(); }
            CHECK(!what.empty());
            CHECK(reg.hasRole("keep"));                            // loadEditingFromFile: keeps the draft too
        }
    }
    // a sound theme loads, with everything the format allows
    {
        ThemeRegistry reg;
        reg.loadFromString(R"({ "$tokens": {"accent": "#336699", "gap": 8},
                                "base":   {"fontSize": 13, "textColor": "$accent", "padding": "$gap"},
                                "button": {"extends": "base", "borderRadius": 4, "backgroundColor": "#102030"},
                                "empty":  {} })");
        CHECK(reg.styleFor("button").fontSize == 13);
        CHECK(reg.styleFor("button").textColor == "#336699");
        CHECK(reg.hasRole("empty"));
        CHECK(ThemeRegistry::problemsIn("{}").empty());
    }
}

TEST_CASE("Theme TH-6: strict checking of arbitrary text raises or returns, and never changes the registry on a raise", "[theme][review][strict]") {
    StrictOn on;
    std::mt19937 rng(20261207);
    const std::string seed = R"({"$tokens": {"t": "#fff"}, "a": {"extends": "b", "fontSize": 12, "textColor": "$t"}, "b": {"padding": 4}})";
    for (int n = 0; n < 4000; ++n) {
        std::string s = seed;
        int edits = 1 + rng() % 4;
        for (int e = 0; e < edits && !s.empty(); ++e) {
            size_t at = rng() % s.size();
            switch (rng() % 4) {
                case 0: s.erase(at, 1 + rng() % 3); break;
                case 1: s[at] = (char)(rng() % 256); break;
                case 2: s.insert(at, 1, "{}\":,$\\\n x1"[rng() % 12]); break;
                case 3: s.resize(at); break;
            }
        }
        ThemeRegistry reg; reg.loadFromString(R"({"keep": {"fontSize": 21}})");
        bool raised = false;
        try { reg.loadFromString(s); } catch (const ::Yeet::Core::Exception&) { raised = true; }
        if (raised) { REQUIRE(reg.hasRole("keep")); REQUIRE(reg.styleFor("keep").fontSize == 21); }
        else        { REQUIRE(ThemeRegistry::problemsIn(s).empty()); }
    }
}
