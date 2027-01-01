// yeet_graphics_bitmap.h — Yeet Standard Library: Yeet.Graphics.Bitmap
// Yeet usage: import Yeet.Graphics.Bitmap: <names>;
//
// Headless raster images — decode, inspect, manipulate, and encode pixels with
// no UI, no display, and no system libraries. Backed by the vendored,
// public-domain stb single headers (stb_image / stb_image_resize2 /
// stb_image_write); all stb code is confined to yeet_graphics_bitmap.cpp so this
// header stays light and the codecs never leak into other translation units.
//
// Pixel model: 8-bit RGBA, row-major, top-to-bottom, tightly packed
// (stride == width*4). A pixel packs into an Int as 0xRRGGBBAA (red high byte,
// alpha low byte).
// SPDX-License-Identifier: GPL-3.0-or-later WITH Yeet-Runtime-Library-Exception-1.0
// Part of the Yeet Runtime Library: GPLv3 with the Yeet Runtime Library Exception
// (LICENSE.RUNTIME-EXCEPTION at the repository root). A program built with Yeet may
// include this code and be distributed under terms of its author's choice.
#pragma once

#include "yeet_core.h"
#include <vector>
#include <memory>
#include <cstdint>

// Yeet API breadcrumb macros — defined AFTER the includes (R3 / §5.9): yeet_core.h may #undef
// YEET_API at its end. No-ops in a normal build.
//
// Return nullability (null-safety, Option A): this module's stub sets
// "derive_ptr_nullability", so a return's nullability is carried by its C++ TYPE, not
// by a mark — a bare ::std::shared_ptr<T> return is nullable (Yeet sees `T?`); a
// ::Yeet::Core::NonNull<T> return is non-optional (`T`). blankWidth:height: always constructs a
// Bitmap (an invalid, empty one for a non-positive size); fromFile:/fromBytes: throw on a decode
// failure and resizeTo:/crop: on a bad size or an empty receiver — every Bitmap return is NonNull.
#if defined(YEET_GENERATING)
  #define YEET_API           [[clang::annotate("yeet:api")]]
  #define YEET_API_AS(sel)   [[clang::annotate("yeet:api:as=" sel)]]
  #define YEET_PROP          [[clang::annotate("yeet:prop")]]
#else
  #define YEET_API
  #define YEET_API_AS(sel)
  #define YEET_PROP
#endif

namespace Yeet::Graphics::Bitmap {

class Bitmap;
using BitmapPtr = ::std::shared_ptr<Bitmap>;

/// @lane data
class Bitmap : public ::Yeet::Core::rt::Homed {
public:
    int64_t _w = 0;
    int64_t _h = 0;
    ::std::vector<uint8_t> _rgba;   // _w*_h*4 bytes, RGBA8 top-down

    // The largest bitmap: 1 GiB of pixels (16384 x 16384, the
    // most the decoder will produce — STBI_MAX_DIMENSIONS). Every size used to be taken
    // as given and multiplied in 64 bits: `w * h * 4` for 2^32 x 2^32 wraps to 0, so the
    // buffer was EMPTY while width and height said otherwise, isValid (the same
    // multiplication) said true, and setPixel: / pixelAt: indexed straight past it.
    // _byte_count is the one place sizes are multiplied; it raises instead.
    static constexpr int64_t kMaxBytes = int64_t(1) << 30;
    static size_t _byte_count(int64_t w, int64_t h, const char* who);

    Bitmap() = default;
    Bitmap(int64_t w, int64_t h)
        : _w(w), _h(h), _rgba((w > 0 && h > 0) ? _byte_count(w, h, "Bitmap") : 0, 0) {}

    // ── construction (the decoders return nullptr on failure; blank never does) ──
    /// Decode an image file (PNG/JPEG/BMP/GIF/TGA/…), up to 16384 pixels a side. Throws (a Core Exception with the path and the decoder's reason) if the file cannot be read or decoded; the result is never null.
    /// Security: decoding uses stb_image, which parses the file in-process; a maliciously crafted image is a memory-safety hazard, so decode input from an untrusted source behind a sandbox (Yeet.System.Sandbox) or in a separate process.
    YEET_API static ::Yeet::Core::NonNull<Bitmap> fromFile(const ::std::string& path);
    /// Decode an in-memory image. Throws (with the decoder's reason) for empty or undecodable bytes; the result is never null.
    /// Security: decoding uses stb_image, which parses the bytes in-process; bytes from a network or an upload are untrusted, so treat a crafted image as a memory-safety hazard and decode behind a sandbox (Yeet.System.Sandbox) or in a separate process.
    YEET_API static ::Yeet::Core::NonNull<Bitmap> fromBytes(const ::Yeet::Core::Bytes& bytes);
    // The size an encoded image says it has, read from its header without decoding it
    // (C++ callers only — the UI's picture cache asks before it commits to the pixels).
    // False if the bytes are not an image the decoder knows.
    static bool probe(const uint8_t* data, size_t size, int64_t& w, int64_t& h) noexcept;
    /// A transparent w×h canvas; for a non-positive width or height the bitmap is empty (isValid is false), never nil. Raises for a size above 1 GiB of pixels (16384×16384).
    YEET_API_AS("blankWidth:height:")
    static ::Yeet::Core::NonNull<Bitmap> blank(int64_t w, int64_t h);

    // ── inspection (exposed as .width / .height / .isValid) ──
    /// The image width in pixels.
    YEET_API int64_t get_width()  const { return _w; }
    /// The image height in pixels.
    YEET_API int64_t get_height() const { return _h; }
    /// Whether the bitmap holds a valid, correctly-sized pixel buffer.
    YEET_API bool    get_isValid() const {
        return _w > 0 && _h > 0 && _w <= kMaxBytes && _h <= kMaxBytes / 4 / _w
               && _rgba.size() == static_cast<size_t>(_w) * static_cast<size_t>(_h) * 4;
    }

    /// The pixel at (x, y) as 0xRRGGBBAA; 0 if out of bounds.
    YEET_API int64_t pixelAt(int64_t x, int64_t y) const;

    // ── mutation ──
    /// Set the pixel at (x, y) to an 0xRRGGBBAA value; ignored if out of bounds.
    YEET_API_AS("setPixel:y:to:")
    void setPixel(int64_t x, int64_t y, int64_t rgba);

    // ── transforms (return NEW bitmaps; the receiver is left unchanged) ──
    /// A new bitmap resampled to w×h (high-quality sRGB); the receiver is unchanged. Throws for a non-positive size, a size above 1 GiB of pixels, an invalid (empty) receiver, or a resampling failure; the result is never null.
    YEET_API_AS("resizeTo:height:")
    ::Yeet::Core::NonNull<Bitmap> resizeTo(int64_t w, int64_t h) const;
    /// A new bitmap cropped to the given rectangle (the part outside the receiver is transparent); the receiver is unchanged. Throws for a non-positive size, a size above 1 GiB of pixels, or an invalid (empty) receiver; the result is never null.
    YEET_API_AS("crop:y:width:height:")
    ::Yeet::Core::NonNull<Bitmap> crop(int64_t x, int64_t y, int64_t w, int64_t h) const;

    // ── encode ──
    /// Encode to bytes in the given format ("png" | "jpg"/"jpeg" | "bmp"); empty for an empty bitmap or a format it cannot write. Raises for a PNG of more than 512 MiB of pixels (about 11585×11585), which the encoder cannot hold.
    YEET_API ::Yeet::Core::Bytes toBytes(const ::std::string& format) const;
};

}  // namespace Yeet::Graphics::Bitmap

// Module-local scaffolding; leave no unprefixed macro behind (contract R3).
#undef YEET_API
#undef YEET_API_AS
#undef YEET_PROP
