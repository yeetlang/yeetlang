// test_ui_present.cpp — verifies the UI → Bitmap bridge without Blend2D.
//
// prgb32_to_bitmap() is the exact converter UIWindow::renderToBitmap() uses to turn
// the Blend2D PRGB32 buffer into an RGBA8 Bitmap. Here we feed it a synthetic
// PRGB32 buffer (with a padded stride and deliberately non-opaque source alpha) and
// check the channel mapping + opaque-forcing. (Until it also round-tripped
// the Bitmap through Yeet.Graphics.Render's GL Offscreen::presentBitmap; Render was
// pruned from the platform, and that half went with it.)

#include "yeet_graphics_ui_present.h"
#include "yeet_graphics_bitmap.h"
#include <cstdio>
#include <cstdint>
#include <vector>

using namespace ::Yeet::Core;
using namespace ::Yeet::Graphics::Bitmap;
using namespace ::Yeet::Graphics::UI;

static int g_fail = 0;
#define CHECK(cond) do { if (!(cond)) { \
    fprintf(stderr, "FAIL  %s:%d  %s\n", __FILE__, __LINE__, #cond); ++g_fail; } } while (0)

int main() {
    const int64_t W = 60, H = 40;
    const int64_t pad = 16;                       // extra bytes per row → stride > W*4
    const int64_t stride = W * 4 + pad;

    // Synthetic Blend2D PRGB32 buffer: 0xAARRGGBB, with non-opaque alpha (0x80) to
    // confirm the bridge forces opaque, matching the depth-24 xcb_put_image blit.
    ::std::vector<uint8_t> buf((size_t)(stride * H), 0);
    auto src_rgb = [&](int x, int y, int& r, int& g, int& b) {
        r = (x * 255) / (W - 1);
        g = (y * 255) / (H - 1);
        b = ((x + y) * 255) / (W + H - 2);
    };
    for (int y = 0; y < H; ++y) {
        uint32_t* row = (uint32_t*)(buf.data() + y * stride);
        for (int x = 0; x < W; ++x) {
            int r, g, b; src_rgb(x, y, r, g, b);
            row[x] = (0x80u << 24) | ((uint32_t)r << 16) | ((uint32_t)g << 8) | (uint32_t)b;
        }
    }

    BitmapPtr bmp = prgb32_to_bitmap((const uint32_t*)buf.data(), W, H, stride);
    CHECK(bmp && bmp->get_width() == W && bmp->get_height() == H);

    // Channel mapping + opaque alpha, across a few sampled pixels (incl. corners).
    int bad = 0;
    for (int y = 0; y < H; ++y)
        for (int x = 0; x < W; ++x) {
            int r, g, b; src_rgb(x, y, r, g, b);
            int64_t want = ((int64_t)r << 24) | ((int64_t)g << 16) | ((int64_t)b << 8) | 0xFF;
            if (bmp->pixelAt(x, y) != want) ++bad;
        }
    CHECK(bad == 0);

    if (g_fail == 0) {
        printf("prgb32->bitmap: channel map + opaque-forcing OK (stride %lld, pad %lld)\n",
               (long long)stride, (long long)pad);
        printf("  (0,0) 0x%08llX   (W-1,H-1) 0x%08llX\n",
               (unsigned long long)bmp->pixelAt(0, 0),
               (unsigned long long)bmp->pixelAt(W - 1, H - 1));
        printf("ALL UI-PRESENT TESTS PASSED\n");
        return 0;
    }
    fprintf(stderr, "%d CHECK(s) FAILED\n", g_fail);
    return 1;
}
