// yeet_graphics_bitmap.cpp — Bitmap module implementation.
//
// This translation unit owns the stb single-header implementations. They are
// compiled with the *_STATIC macros so every stb symbol has internal linkage:
// none is exported (contract R2), so a wad that bundles stb can't collide with
// them. The headless UI encodes its PNGs through Bitmap (imports step 3-8b; it
// had a copy of stb_image_write of its own).
// SPDX-License-Identifier: GPL-3.0-or-later WITH Yeet-Runtime-Library-Exception-1.0
// Part of the Yeet Runtime Library: GPLv3 with the Yeet Runtime Library Exception
// (LICENSE.RUNTIME-EXCEPTION at the repository root). A program built with Yeet may
// include this code and be distributed under terms of its author's choice.
#include "yeet_graphics_bitmap.h"

#include <cctype>
#include <climits>
#include <cstring>
#include <new>

#define STB_IMAGE_STATIC
// stb_image's default limit is 1<<24 pixels PER SIDE, so a crafted
// header claiming 40 000 x 40 000 made the decoder attempt a 6.4 GB allocation
// before any pixel data was read. 16 384 per side (a 1 GiB RGBA frame at the
// extreme) is far above any desktop use; a larger image fails cleanly in
// stbi_load with "too large" instead of exhausting memory. Override at compile
// time if you really decode larger files.
#ifndef STBI_MAX_DIMENSIONS
#define STBI_MAX_DIMENSIONS 16384
#endif
#define STB_IMAGE_IMPLEMENTATION
#include "stb_image.h"

#define STB_IMAGE_RESIZE_STATIC
#define STB_IMAGE_RESIZE_IMPLEMENTATION
#include "stb_image_resize2.h"

#define STB_IMAGE_WRITE_STATIC
#define STB_IMAGE_WRITE_IMPLEMENTATION
#include "stb_image_write.h"

namespace Yeet::Graphics::Bitmap {

// the byte count of a w x h bitmap, or an exception. The limit is
// checked by division, so nothing here can overflow.
size_t Bitmap::_byte_count(int64_t w, int64_t h, const char* who) {
    if (w <= 0 || h <= 0) return 0;
    if (w > kMaxBytes / 4 || h > kMaxBytes / 4 / w)
        throw ::Yeet::Core::Exception(::std::string(who) + ": " + ::std::to_string(w) + "x" + ::std::to_string(h)
                                      + " is too large (a bitmap holds at most 1 GiB of pixels, 16384x16384)");
    return static_cast<size_t>(w) * static_cast<size_t>(h) * 4;
}

// A new w x h bitmap, with "out of memory" as a Yeet exception: a 1 GiB request can fail
// on a small machine, and std::bad_alloc is a native exception no typed catch sees.
static BitmapPtr _make(int64_t w, int64_t h, const char* who) {
    Bitmap::_byte_count(w, h, who);
    try { return ::std::make_shared<Bitmap>(w, h); }
    catch (const ::std::bad_alloc&) {
        throw ::Yeet::Core::Exception(::std::string(who) + ": not enough memory for a " + ::std::to_string(w) + "x" + ::std::to_string(h) + " bitmap");
    }
}

// Null-safety follow-up 5: the decoders and transforms throw a ::Yeet::Core::Exception
// (with the decoder's reason) and return NonNull<Bitmap>; a failure is never a nil.
static BitmapPtr _adopt(unsigned char* data, int w, int h, const ::std::string& what) {
    if (!data) {
        const char* why = stbi_failure_reason();
        throw ::Yeet::Core::Exception(what + ": " + (why ? why : "undecodable image"));
    }
    auto bm = ::std::make_shared<Bitmap>();
    bm->_w = w;
    bm->_h = h;
    try { bm->_rgba.assign(data, data + static_cast<size_t>(w) * h * 4); }
    catch (const ::std::bad_alloc&) {
        stbi_image_free(data);
        throw ::Yeet::Core::Exception(what + ": not enough memory for a " + ::std::to_string(w) + "x" + ::std::to_string(h) + " image");
    }
    stbi_image_free(data);
    return bm;
}

::Yeet::Core::NonNull<Bitmap> Bitmap::fromFile(const ::std::string& path) {
    // P-3: a NUL in the path names the file before it (the decoder takes a C string).
    if (path.find('\0') != ::std::string::npos)
        throw ::Yeet::Core::Exception("Bitmap.fromFile: the path has a NUL byte in it");
    int w = 0, h = 0, n = 0;
    // Sequence the load before reading w/h: argument evaluation order is
    // unspecified, so stbi_load(...) must complete before _adopt reads w/h.
    unsigned char* data = stbi_load(path.c_str(), &w, &h, &n, 4);
    return _adopt(data, w, h, "Bitmap.fromFile: cannot decode " + path);
}

bool Bitmap::probe(const uint8_t* data, size_t size, int64_t& w, int64_t& h) noexcept {
    w = 0; h = 0;
    if (!data || size == 0 || size > static_cast<size_t>(INT_MAX)) return false;
    int iw = 0, ih = 0, n = 0;
    if (!stbi_info_from_memory(data, static_cast<int>(size), &iw, &ih, &n) || iw <= 0 || ih <= 0) return false;
    w = iw; h = ih;
    return true;
}

::Yeet::Core::NonNull<Bitmap> Bitmap::fromBytes(const ::Yeet::Core::Bytes& bytes) {
    if (bytes._buf.empty()) throw ::Yeet::Core::Exception("Bitmap.fromBytes: the bytes are empty");
    // P-3: the decoder takes the length as an int; a longer buffer was cut to its low 32 bits.
    if (bytes._buf.size() > static_cast<size_t>(INT_MAX))
        throw ::Yeet::Core::Exception("Bitmap.fromBytes: " + ::std::to_string(bytes._buf.size()) + " bytes is more than the decoder takes (2 GiB)");
    int w = 0, h = 0, n = 0;
    unsigned char* data = stbi_load_from_memory(bytes._buf.data(), static_cast<int>(bytes._buf.size()), &w, &h, &n, 4);
    return _adopt(data, w, h, "Bitmap.fromBytes: cannot decode " + ::std::to_string(bytes._buf.size()) + " bytes");
}

// NonNull (null-safety A): blank always constructs a Bitmap (empty for bad sizes), never null.
::Yeet::Core::NonNull<Bitmap> Bitmap::blank(int64_t w, int64_t h) {
    if (w <= 0 || h <= 0) return ::std::make_shared<Bitmap>();
    return _make(w, h, "Bitmap.blankWidth:height:");
}

int64_t Bitmap::pixelAt(int64_t x, int64_t y) const {
    if (x < 0 || y < 0 || x >= _w || y >= _h) return 0;
    size_t i = (static_cast<size_t>(y) * _w + x) * 4;
    uint32_t r = _rgba[i], g = _rgba[i + 1], b = _rgba[i + 2], a = _rgba[i + 3];
    return static_cast<int64_t>((r << 24) | (g << 16) | (b << 8) | a);
}

void Bitmap::setPixel(int64_t x, int64_t y, int64_t rgba) {
    if (x < 0 || y < 0 || x >= _w || y >= _h) return;
    size_t i = (static_cast<size_t>(y) * _w + x) * 4;
    uint32_t v = static_cast<uint32_t>(rgba);
    _rgba[i]     = static_cast<uint8_t>((v >> 24) & 0xFF);
    _rgba[i + 1] = static_cast<uint8_t>((v >> 16) & 0xFF);
    _rgba[i + 2] = static_cast<uint8_t>((v >> 8) & 0xFF);
    _rgba[i + 3] = static_cast<uint8_t>(v & 0xFF);
}

::Yeet::Core::NonNull<Bitmap> Bitmap::resizeTo(int64_t w, int64_t h) const {
    if (w <= 0 || h <= 0) throw ::Yeet::Core::Exception("Bitmap.resizeTo: size must be positive (got " + ::std::to_string(w) + "x" + ::std::to_string(h) + ")");
    if (!get_isValid()) throw ::Yeet::Core::Exception("Bitmap.resizeTo: the receiver is an empty bitmap");
    auto out = _make(w, h, "Bitmap.resizeTo:height:");     // (the resampler takes ints: 2^32 + 5 used to be 5)
    unsigned char* r = stbir_resize_uint8_srgb(
        _rgba.data(), static_cast<int>(_w), static_cast<int>(_h), 0,
        out->_rgba.data(), static_cast<int>(w), static_cast<int>(h), 0,
        STBIR_RGBA);
    if (!r) throw ::Yeet::Core::Exception("Bitmap.resizeTo: resampling to " + ::std::to_string(w) + "x" + ::std::to_string(h) + " failed");
    return out;
}

::Yeet::Core::NonNull<Bitmap> Bitmap::crop(int64_t x, int64_t y, int64_t w, int64_t h) const {
    if (w <= 0 || h <= 0) throw ::Yeet::Core::Exception("Bitmap.crop: size must be positive (got " + ::std::to_string(w) + "x" + ::std::to_string(h) + ")");
    if (!get_isValid()) throw ::Yeet::Core::Exception("Bitmap.crop: the receiver is an empty bitmap");
    auto out = _make(w, h, "Bitmap.crop:y:width:height:");  // zero-filled: what lies outside the receiver stays transparent
    // The part of the rectangle that lies inside the receiver, in the receiver's
    // coordinates: [x0, x1) x [y0, y1). Computed by clamping x and y first, so
    // `x + col` is never formed for an x near the ends of the Int range (it overflowed).
    const int64_t x0 = x < 0 ? 0 : (x > _w ? _w : x);
    const int64_t y0 = y < 0 ? 0 : (y > _h ? _h : y);
    // The far edge, min(_w, x + w): formed only when x < _w, where x + w cannot overflow
    // (x is below a bitmap's width and w is at most a bitmap's width).
    auto far_edge = [](int64_t at, int64_t len, int64_t near, int64_t limit) {
        if (at >= limit) return near;
        const int64_t e = at + len;
        return e < near ? near : (e > limit ? limit : e);
    };
    const int64_t x1 = far_edge(x, w, x0, _w);
    const int64_t y1 = far_edge(y, h, y0, _h);
    if (x1 > x0 && y1 > y0) {
        const size_t n = static_cast<size_t>(x1 - x0) * 4;
        for (int64_t sy = y0; sy < y1; ++sy) {
            const size_t si = (static_cast<size_t>(sy) * _w + static_cast<size_t>(x0)) * 4;
            const size_t di = (static_cast<size_t>(sy - y) * w + static_cast<size_t>(x0 - x)) * 4;
            ::std::memcpy(&out->_rgba[di], &_rgba[si], n);
        }
    }
    return out;
}

static void _append_cb(void* ctx, void* data, int size) {
    auto* v = reinterpret_cast<::std::vector<uint8_t>*>(ctx);
    auto* p = reinterpret_cast<unsigned char*>(data);
    v->insert(v->end(), p, p + size);
}

::Yeet::Core::Bytes Bitmap::toBytes(const ::std::string& format) const {
    ::Yeet::Core::Bytes out;
    if (!get_isValid()) return out;
    ::std::string f;
    for (char c : format) f += static_cast<char>(::std::tolower(static_cast<unsigned char>(c)));
    int ok = 0;
    int w = static_cast<int>(_w), h = static_cast<int>(_h);
    // P-2: the PNG writer keeps its output in a buffer whose capacity is an int that it
    // doubles; past about 1 GiB of output the doubling overflows and it writes outside the
    // buffer. 512 MiB of pixels cannot produce that much (its worst case adds an eighth).
    if (f == "png" && _rgba.size() > (size_t(1) << 29))
        throw ::Yeet::Core::Exception("Bitmap.toBytes: a " + ::std::to_string(_w) + "x" + ::std::to_string(_h)
                                      + " bitmap is too large to encode as PNG (the limit is 512 MiB of pixels, about 11585x11585)");
    if (f == "png")
        ok = stbi_write_png_to_func(_append_cb, &out._buf, w, h, 4, _rgba.data(), w * 4);
    else if (f == "jpg" || f == "jpeg")
        ok = stbi_write_jpg_to_func(_append_cb, &out._buf, w, h, 4, _rgba.data(), 90);
    else if (f == "bmp")
        ok = stbi_write_bmp_to_func(_append_cb, &out._buf, w, h, 4, _rgba.data());
    if (!ok) out._buf.clear();
    return out;
}

}  // namespace Yeet::Graphics::Bitmap
