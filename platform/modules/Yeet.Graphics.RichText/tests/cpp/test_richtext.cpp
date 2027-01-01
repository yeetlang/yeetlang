// test_richtext.cpp — RichText attributed-text model (renderer-free, hermetic).
#include <catch2/catch_all.hpp>
#include "yeet_graphics_richtext.h"
#include <string>

using namespace ::Yeet::Core;
using namespace ::Yeet::Graphics::RichText;

TEST_CASE("RichText builder records styled runs in order", "[richtext]") {
    auto rt = RichText::create();
    rt->append("plain ");
    rt->appendBold("bold ");
    rt->appendItalic("italic ");
    rt->appendColored("red", "#ff0000");

    REQUIRE(rt->count() == 4);
    REQUIRE(rt->plainText() == "plain bold italic red");
    REQUIRE(rt->length() == (int64_t)std::string("plain bold italic red").size());
    REQUIRE_FALSE(rt->isEmpty());

    REQUIRE(rt->textAt(0) == "plain ");
    REQUIRE(rt->boldAt(0) == false);

    REQUIRE(rt->boldAt(1) == true);
    REQUIRE(rt->italicAt(1) == false);

    REQUIRE(rt->italicAt(2) == true);
    REQUIRE(rt->boldAt(2) == false);

    REQUIRE(rt->textAt(3) == "red");
    REQUIRE(rt->colorAt(3) == "#ff0000");
}

TEST_CASE("RichText convenience appenders set the right single attribute", "[richtext]") {
    auto rt = RichText::create();
    rt->appendBoldItalic("bi");
    rt->appendUnderlined("u");
    rt->appendStruck("s");
    rt->appendHighlighted("hl", "#ffff00");

    REQUIRE(rt->boldAt(0) == true);
    REQUIRE(rt->italicAt(0) == true);
    REQUIRE(rt->underlineAt(1) == true);
    REQUIRE(rt->strikeAt(2) == true);
    REQUIRE(rt->bgColorAt(3) == "#ffff00");
    REQUIRE(rt->colorAt(3) == "");        // highlight leaves fg inherited
}

TEST_CASE("RichText appendRun captures the full attribute set", "[richtext]") {
    auto rt = RichText::create();
    rt->appendRun("everything", true, true, true, true, "#112233", "#445566");
    REQUIRE(rt->boldAt(0));
    REQUIRE(rt->italicAt(0));
    REQUIRE(rt->underlineAt(0));
    REQUIRE(rt->strikeAt(0));
    REQUIRE(rt->colorAt(0) == "#112233");
    REQUIRE(rt->bgColorAt(0) == "#445566");
}

TEST_CASE("RichText inline size/font apply to the last run only", "[richtext]") {
    auto rt = RichText::create();
    rt->append("normal");
    rt->append("big");
    rt->setLastSize(28);
    rt->setLastFont("/fonts/Custom.ttf");

    REQUIRE(rt->sizeAt(0) == 0);                 // inherit
    REQUIRE(rt->fontAt(0) == "");
    REQUIRE(rt->sizeAt(1) == 28);
    REQUIRE(rt->fontAt(1) == "/fonts/Custom.ttf");
}

TEST_CASE("RichText defaults; out-of-range access raises", "[richtext]") {
    auto rt = RichText::create();
    REQUIRE(rt->isEmpty());
    REQUIRE(rt->count() == 0);
    REQUIRE(rt->length() == 0);
    REQUIRE(rt->plainText() == "");
    // Owner's decision : an index that names no run raises (this test used to
    // pin "safe defaults" — "", false and 0, which a real run can also hold).
    REQUIRE_THROWS_AS(rt->textAt(0), ::Yeet::Core::Exception);
    REQUIRE_THROWS_AS(rt->boldAt(5), ::Yeet::Core::Exception);
    REQUIRE_THROWS_AS(rt->colorAt(-1), ::Yeet::Core::Exception);
    REQUIRE_THROWS_AS(rt->sizeAt(99), ::Yeet::Core::Exception);
    // ...and so do the "last run" setters when there is no run
    REQUIRE_THROWS_AS(rt->setLastSize(12), ::Yeet::Core::Exception);
    REQUIRE_THROWS_AS(rt->setLastFont("/f.ttf"), ::Yeet::Core::Exception);

    rt->append("x");
    rt->clear();
    REQUIRE(rt->isEmpty());
}

TEST_CASE("RichText: every per-run accessor checks its index, and says which", "[richtext][review]") {
    auto rt = RichText::create();
    rt->appendBold("a"); rt->appendColored("b", "#fff");
    for (int64_t i : {(int64_t)-1, (int64_t)2, (int64_t)99, INT64_MAX, INT64_MIN}) {
        REQUIRE_THROWS_AS(rt->textAt(i), ::Yeet::Core::Exception);
        REQUIRE_THROWS_AS(rt->boldAt(i), ::Yeet::Core::Exception);
        REQUIRE_THROWS_AS(rt->italicAt(i), ::Yeet::Core::Exception);
        REQUIRE_THROWS_AS(rt->underlineAt(i), ::Yeet::Core::Exception);
        REQUIRE_THROWS_AS(rt->strikeAt(i), ::Yeet::Core::Exception);
        REQUIRE_THROWS_AS(rt->colorAt(i), ::Yeet::Core::Exception);
        REQUIRE_THROWS_AS(rt->bgColorAt(i), ::Yeet::Core::Exception);
        REQUIRE_THROWS_AS(rt->sizeAt(i), ::Yeet::Core::Exception);
        REQUIRE_THROWS_AS(rt->fontAt(i), ::Yeet::Core::Exception);
    }
    try { rt->sizeAt(7); FAIL("did not raise"); }
    catch (const ::Yeet::Core::Exception& e) { REQUIRE(std::string(e.what()) == "RichText sizeAt: index 7 is out of range (the text has 2 runs)"); }
    // in range is unchanged
    REQUIRE(rt->boldAt(0));  REQUIRE(rt->colorAt(1) == "#fff");  REQUIRE(rt->sizeAt(1) == 0);
    // a size is 0 (inherit) or more
    REQUIRE_THROWS_AS(rt->setLastSize(-1), ::Yeet::Core::Exception);
    REQUIRE_THROWS_AS(rt->setLastSize(INT64_MIN), ::Yeet::Core::Exception);
    rt->setLastSize(0);  REQUIRE(rt->sizeAt(1) == 0);
    rt->setLastSize(18); REQUIRE(rt->sizeAt(1) == 18);
    rt->clear();
    REQUIRE_THROWS_AS(rt->setLastSize(18), ::Yeet::Core::Exception);
}
