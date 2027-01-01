// yeet_graphics_ui_present.h — bridge the blend2d-rasterized UI into the GL present
// path. Deliberately free of any Blend2D dependency: it operates on a raw 32-bit
// pixel buffer, so it can be unit-tested without Blend2D and reused by both the UI
// window (which has Blend2D) and tests/tools (which need not).
//
// Blend2D's BL_FORMAT_PRGB32 stores each pixel as a native-endian uint32 laid out
// 0xAARRGGBB (premultiplied alpha). The on-screen UI window blits this to X with
// xcb_put_image at depth 24 — i.e. RGB only, alpha ignored, fully opaque. To match
// that exactly when presenting through OpenGL we take the RGB channels and force
// alpha opaque. (Compositing the UI over 3D content with real transparency is a
// later enhancement: keep the source alpha and present with GL blending enabled.)
// SPDX-License-Identifier: GPL-3.0-or-later WITH Yeet-Runtime-Library-Exception-1.0
// Part of the Yeet Runtime Library: GPLv3 with the Yeet Runtime Library Exception
// (LICENSE.RUNTIME-EXCEPTION at the repository root). A program built with Yeet may
// include this code and be distributed under terms of its author's choice.

#pragma once

#include "yeet_graphics_bitmap.h"   // BitmapPtr / Bitmap (RGBA8, top-down)
#include <cstdint>

namespace Yeet::Graphics::UI {

// Convert a PRGB32 buffer (top-down, `stride_bytes` per row, may exceed w*4) into
// an opaque RGBA8 Bitmap ready for Offscreen/GLWindow::presentBitmap.
inline ::Yeet::Graphics::Bitmap::BitmapPtr prgb32_to_bitmap(const uint32_t* pixels, int64_t w, int64_t h,
                                  int64_t stride_bytes) {
    ::Yeet::Graphics::Bitmap::BitmapPtr bmp = ::Yeet::Graphics::Bitmap::Bitmap::blank(w, h);
    if (!bmp || !pixels) return bmp;
    for (int64_t y = 0; y < h; ++y) {
        const uint32_t* row =
            (const uint32_t*)((const uint8_t*)pixels + y * stride_bytes);
        for (int64_t x = 0; x < w; ++x) {
            uint32_t p = row[x];                       // 0xAARRGGBB
            int64_t r = (p >> 16) & 0xFF;
            int64_t g = (p >> 8)  & 0xFF;
            int64_t b =  p        & 0xFF;
            bmp->setPixel(x, y, (r << 24) | (g << 16) | (b << 8) | 0xFF);  // 0xRRGGBBAA, opaque
        }
    }
    return bmp;
}

}  // namespace Yeet::Graphics::UI
