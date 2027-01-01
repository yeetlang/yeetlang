// test_bitmap.cpp — headless Bitmap module (GFX-1): decode, manipulate, encode.
// Pure stb; no blend2d, no display — fully exercised here.

#include <catch2/catch_all.hpp>
#include "yeet_graphics_bitmap.h"

using namespace ::Yeet::Core;
using namespace ::Yeet::Graphics::Bitmap;

// pack helper matching Bitmap's 0xRRGGBBAA convention
static int64_t rgba(int r, int g, int b, int a) {
    return (int64_t)(((uint32_t)r << 24) | ((uint32_t)g << 16) | ((uint32_t)b << 8) | (uint32_t)a);
}

TEST_CASE("Bitmap blank + pixel get/set round-trips exactly", "[bitmap]") {
    auto bm = Bitmap::blank(4, 3);
    REQUIRE(bm->get_width() == 4);
    REQUIRE(bm->get_height() == 3);
    REQUIRE(bm->get_isValid());
    REQUIRE(bm->pixelAt(0, 0) == 0);                 // starts transparent
    bm->setPixel(2, 1, rgba(10, 20, 30, 255));
    REQUIRE(bm->pixelAt(2, 1) == rgba(10, 20, 30, 255));
    REQUIRE(bm->pixelAt(99, 99) == 0);               // out of bounds
    bm->setPixel(99, 99, rgba(1, 2, 3, 4));          // ignored, no crash
}

TEST_CASE("Bitmap PNG encode -> decode is lossless", "[bitmap][png]") {
    auto bm = Bitmap::blank(8, 8);
    bm->setPixel(0, 0, rgba(255, 0, 0, 255));
    bm->setPixel(7, 7, rgba(0, 128, 64, 200));
    Bytes png = bm->toBytes("png");
    REQUIRE(png._buf.size() > 8);
    // PNG signature
    REQUIRE(png._buf[0] == 0x89);
    REQUIRE(png._buf[1] == 'P');
    auto back = Bitmap::fromBytes(png);
    REQUIRE(back != nullptr);
    REQUIRE(back->get_width() == 8);
    REQUIRE(back->get_height() == 8);
    REQUIRE(back->pixelAt(0, 0) == rgba(255, 0, 0, 255));
    REQUIRE(back->pixelAt(7, 7) == rgba(0, 128, 64, 200));
}

TEST_CASE("Bitmap BMP encode -> decode preserves opaque pixels", "[bitmap][bmp]") {
    auto bm = Bitmap::blank(3, 2);
    bm->setPixel(1, 1, rgba(12, 34, 56, 255));
    Bytes bmp = bm->toBytes("bmp");
    REQUIRE(bmp._buf.size() > 2);
    REQUIRE(bmp._buf[0] == 'B');
    REQUIRE(bmp._buf[1] == 'M');
    auto back = Bitmap::fromBytes(bmp);
    REQUIRE(back != nullptr);
    REQUIRE(back->get_width() == 3);
    REQUIRE(back->pixelAt(1, 1) == rgba(12, 34, 56, 255));
}

TEST_CASE("Bitmap JPEG encode produces a decodable image", "[bitmap][jpg]") {
    auto bm = Bitmap::blank(16, 16);
    for (int y = 0; y < 16; ++y)
        for (int x = 0; x < 16; ++x)
            bm->setPixel(x, y, rgba(x * 16, y * 16, 0, 255));
    Bytes jpg = bm->toBytes("jpeg");
    REQUIRE(jpg._buf.size() > 2);
    REQUIRE(jpg._buf[0] == 0xFF);     // JPEG SOI
    REQUIRE(jpg._buf[1] == 0xD8);
    auto back = Bitmap::fromBytes(jpg);             // lossy, but must decode + keep dims
    REQUIRE(back != nullptr);
    REQUIRE(back->get_width() == 16);
    REQUIRE(back->get_height() == 16);
}

TEST_CASE("Bitmap resizeTo changes dimensions and stays valid", "[bitmap][resize]") {
    auto bm = Bitmap::blank(10, 20);
    bm->setPixel(5, 5, rgba(255, 255, 255, 255));
    auto small = bm->resizeTo(5, 10);
    REQUIRE(small != nullptr);
    REQUIRE(small->get_width() == 5);
    REQUIRE(small->get_height() == 10);
    REQUIRE(small->get_isValid());
    REQUIRE(bm->get_width() == 10);                 // original untouched
}

TEST_CASE("Bitmap crop copies the requested sub-rectangle", "[bitmap][crop]") {
    auto bm = Bitmap::blank(6, 6);
    bm->setPixel(3, 3, rgba(9, 8, 7, 255));
    auto c = bm->crop(2, 2, 3, 3);                  // covers (2,2)..(4,4)
    REQUIRE(c != nullptr);
    REQUIRE(c->get_width() == 3);
    REQUIRE(c->get_height() == 3);
    REQUIRE(c->pixelAt(1, 1) == rgba(9, 8, 7, 255)); // (3,3) maps to (1,1) in the crop
    REQUIRE(c->pixelAt(0, 0) == 0);
    auto oob = bm->crop(5, 5, 4, 4);                // partly outside -> zero-filled edges
    REQUIRE(oob != nullptr);
    REQUIRE(oob->pixelAt(3, 3) == 0);
}

TEST_CASE("Bitmap invalid inputs throw (decode / transform) or come back empty (encode)", "[bitmap]") {
    // null-safety follow-up 5: fromBytes/fromFile/resizeTo/crop are NonNull<Bitmap> and throw on failure
    STATIC_REQUIRE(::std::is_same_v<decltype(Bitmap::fromBytes(Bytes{})), ::Yeet::Core::NonNull<Bitmap>>);
    REQUIRE_THROWS_WITH(Bitmap::fromBytes(Bytes{}), Catch::Matchers::ContainsSubstring("the bytes are empty"));
    REQUIRE_THROWS_WITH(Bitmap::fromBytes(Bytes("not an image", 12)), Catch::Matchers::ContainsSubstring("Bitmap.fromBytes: cannot decode"));
    REQUIRE_THROWS_WITH(Bitmap::fromFile("/no/such/image.png"), Catch::Matchers::ContainsSubstring("/no/such/image.png"));
    auto bm = Bitmap::blank(2, 2);
    REQUIRE_THROWS_WITH(bm->resizeTo(0, 5), Catch::Matchers::ContainsSubstring("size must be positive"));
    REQUIRE_THROWS_WITH(bm->crop(0, 0, 0, 1), Catch::Matchers::ContainsSubstring("size must be positive"));
    REQUIRE_THROWS_WITH(Bitmap::blank(0, 0)->resizeTo(1, 1), Catch::Matchers::ContainsSubstring("empty bitmap"));
    REQUIRE(bm->toBytes("tiff")._buf.empty());      // unsupported format
}
