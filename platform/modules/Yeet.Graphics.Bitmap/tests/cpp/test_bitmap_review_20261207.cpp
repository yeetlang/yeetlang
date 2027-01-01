// test_bitmap_review_20261207.cpp — regression tests for the review of
// Yeet.Graphics.Bitmap.

#include <catch2/catch_all.hpp>
#include "yeet_graphics_bitmap.h"
#include <cstdint>
#include <cstdio>
#include <climits>
#include <random>
#include <string>
#include <unistd.h>

using namespace ::Yeet::Graphics::Bitmap;
using ::Yeet::Core::Bytes;
using ::Yeet::Core::Exception;
using Catch::Matchers::ContainsSubstring;

TEST_CASE("Bitmap P-1: a size whose byte count does not fit raises; it is never an empty 'valid' bitmap", "[bitmap][review]") {
    // 2^32 x 2^32: w*h*4 wraps to 0. This used to give a bitmap with an EMPTY buffer whose
    // width, height and isValid all said otherwise — and setPixel: then wrote out of bounds.
    CHECK_THROWS_WITH(Bitmap::blank(int64_t(1) << 32, int64_t(1) << 32), ContainsSubstring("too large"));
    CHECK_THROWS_WITH(Bitmap::blank(INT64_MAX, INT64_MAX), ContainsSubstring("too large"));
    CHECK_THROWS_WITH(Bitmap::blank(INT64_MAX, 1), ContainsSubstring("too large"));
    CHECK_THROWS_WITH(Bitmap::blank(100000, 100000), ContainsSubstring("too large"));   // was a native std::bad_alloc
    CHECK_THROWS_AS(Bitmap::blank(16385, 16384), Exception);                            // one row past 1 GiB

    auto b = Bitmap::blank(4, 4);
    CHECK_THROWS_WITH(b->crop(0, 0, int64_t(1) << 32, int64_t(1) << 32), ContainsSubstring("too large"));
    CHECK_THROWS_WITH(b->resizeTo((int64_t(1) << 32) + 5, 5), ContainsSubstring("too large"));   // the resampler takes ints: this was "5 wide"
    CHECK_THROWS_WITH(b->resizeTo(100000, 100000), ContainsSubstring("too large"));

    // a long thin bitmap is fine: the limit is on the pixel count, not on a side
    auto strip = Bitmap::blank(100000, 2);
    CHECK(strip->get_isValid());
    strip->setPixel(99999, 1, 0x01020304);
    CHECK(strip->pixelAt(99999, 1) == 0x01020304);

    // isValid itself does not multiply its way to a wrong answer
    Bitmap fake; fake._w = int64_t(1) << 32; fake._h = int64_t(1) << 32;
    CHECK_FALSE(fake.get_isValid());
    Bitmap fake2; fake2._w = int64_t(1) << 62; fake2._h = 4;      // 2^62 * 4 * 4 wraps to 0
    CHECK_FALSE(fake2.get_isValid());
}

TEST_CASE("Bitmap P-1: crop gives the same pixels as the definition, for any rectangle", "[bitmap][review]") {
    auto src = Bitmap::blank(7, 5);
    for (int y = 0; y < 5; ++y) for (int x = 0; x < 7; ++x) src->setPixel(x, y, 0x10000000 + (y << 16) + (x << 8) + 0xFF);
    std::mt19937_64 rng(20261207);
    const int64_t edges[] = {INT64_MIN, INT64_MIN + 1, -8, -1, 0, 1, 3, 6, 7, 8, INT64_MAX - 1, INT64_MAX};
    for (int it = 0; it < 4000; ++it) {
        const int64_t x = edges[rng() % 12], y = edges[rng() % 12];
        const int64_t w = 1 + (int64_t)(rng() % 9), h = 1 + (int64_t)(rng() % 9);
        auto c = src->crop(x, y, w, h);
        REQUIRE(c->get_width() == w); REQUIRE(c->get_height() == h);
        bool same = true;
        for (int64_t row = 0; row < h && same; ++row)
            for (int64_t col = 0; col < w && same; ++col) {
                // the definition, in arithmetic that cannot overflow
                const __int128 sx = (__int128)x + col, sy = (__int128)y + row;
                const int64_t want = (sx >= 0 && sy >= 0 && sx < 7 && sy < 5) ? src->pixelAt((int64_t)sx, (int64_t)sy) : 0;
                if (c->pixelAt(col, row) != want) same = false;
            }
        INFO("crop:" << x << " y:" << y << " width:" << w << " height:" << h);
        REQUIRE(same);
    }
}

TEST_CASE("Bitmap P-3: the whole path names the file", "[bitmap][review]") {
    auto b = Bitmap::blank(2, 2);
    b->setPixel(1, 1, 0xAABBCCFF);
    Bytes png = b->toBytes("png");
    const std::string path = "/tmp/_yeet_bitmap_review_" + std::to_string(::getpid()) + ".png";
    FILE* f = ::fopen(path.c_str(), "wb"); REQUIRE(f);
    ::fwrite(png._buf.data(), 1, png._buf.size(), f); ::fclose(f);
    CHECK(Bitmap::fromFile(path)->pixelAt(1, 1) == 0xAABBCCFF);
    CHECK_THROWS_WITH(Bitmap::fromFile(path + std::string("\0.txt", 5)), ContainsSubstring("NUL"));   // decoded the file before the NUL
    ::unlink(path.c_str());
}

TEST_CASE("Bitmap: the encoders and the decoder agree on a noisy image", "[bitmap][review]") {
    auto b = Bitmap::blank(61, 37);
    std::mt19937 rng(7);
    for (int y = 0; y < 37; ++y) for (int x = 0; x < 61; ++x) b->setPixel(x, y, (int64_t)(rng() | 0xFF));
    auto back = Bitmap::fromBytes(b->toBytes("png"));
    REQUIRE(back->get_width() == 61); REQUIRE(back->get_height() == 37);
    CHECK(back->_rgba == b->_rgba);
    CHECK(b->toBytes("gif")._buf.empty());          // a format it cannot write: empty, as documented
    CHECK(Bitmap::blank(0, 0)->toBytes("png")._buf.empty());
}
