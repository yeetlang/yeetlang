// SPDX-License-Identifier: GPL-3.0-or-later WITH Yeet-Runtime-Library-Exception-1.0
// Part of the Yeet Runtime Library: GPLv3 with the Yeet Runtime Library Exception
// (LICENSE.RUNTIME-EXCEPTION at the repository root). A program built with Yeet may
// include this code and be distributed under terms of its author's choice.
// yeet_core_unicode_width.h — TERM-3: terminal display width and grapheme segmentation
// behind String.displayWidth / graphemes / truncatedToWidth:. The policy is the one ratified
// in the terminal handoff (terminal/width/width_ref.py): a grapheme cluster's width is the
// width of its first code point (East-Asian W/F or Emoji_Presentation → 2; Mn/Me and
// non-visible Cf → 0; Hangul medial/final jamo → 0), with VS16 → 2, VS15 → 1, and a
// regional-indicator pair → 2; segmentation is UAX #29 extended grapheme clusters
// (GB3–GB13, GB9c omitted). The code-point tables come from yeet_core_unicode_tables.h,
// generated from the UCD by tools/gen_unicode_width.py. Self-contained; no I/O; no throw.
#ifndef YEET_CORE_UNICODE_WIDTH_H
#define YEET_CORE_UNICODE_WIDTH_H

#include <cstdint>
#include <string>
#include <vector>
#include "yeet_core_unicode_tables.h"

namespace Yeet::Core::uni {

// grapheme-break class ids (mirror the generator's GBP_ENUM order).
enum { G_Other = 0, G_CR = 1, G_LF = 2, G_Control = 3, G_Extend = 4, G_ZWJ = 5,
       G_RI = 6, G_Prepend = 7, G_SpacingMark = 8, G_L = 9, G_V = 10, G_T = 11,
       G_LV = 12, G_LVT = 13 };

inline bool in_pairs(const ::std::uint32_t tbl[][2], int n, ::std::uint32_t c) {
    int lo = 0, hi = n - 1;
    while (lo <= hi) {
        int mid = (lo + hi) / 2;
        if (c < tbl[mid][0]) {
            hi = mid - 1;
        } else if (c > tbl[mid][1]) {
            lo = mid + 1;
        } else {
            return true;
        }
    }
    return false;
}
inline int gbp_class(::std::uint32_t c) {
    int lo = 0, hi = GBP_N - 1;
    while (lo <= hi) {
        int mid = (lo + hi) / 2;
        if (c < GBP[mid][0]) {
            hi = mid - 1;
        } else if (c > GBP[mid][1]) {
            lo = mid + 1;
        } else {
            return (int)GBP[mid][2];
        }
    }
    return G_Other;
}
inline bool is_extpict(::std::uint32_t c)  { return in_pairs(EXTPICT, EXTPICT_N, c); }
inline bool is_vs16base(::std::uint32_t c) { return in_pairs(VS16BASE, VS16BASE_N, c); }

// Width of one code point when it starts a cluster (0, 1 or 2).
inline int cp_width(::std::uint32_t c) {
    if (c < 32 || (0x7F <= c && c < 0xA0)) {
        return 0; // C0/C1 controls
    }
    if (in_pairs(WIDTH2, WIDTH2_N, c)) {
        return 2;
    }
    if (in_pairs(ZEROW, ZEROW_N, c)) {
        return 0;
    }
    return 1;
}

// Decode a UTF-8 string into code points, recording each code point's byte offset. A byte
// that is not valid UTF-8 is taken as a single Latin-1 code point so no input is rejected.
struct Decoded { ::std::vector<::std::uint32_t> cps; ::std::vector<::std::size_t> off; ::std::size_t nbytes; };
inline Decoded decode_utf8(const ::std::string& s) {
    Decoded d; d.nbytes = s.size();
    const unsigned char* b = reinterpret_cast<const unsigned char*>(s.data());
    ::std::size_t i = 0, n = s.size();
    while (i < n) {
        unsigned char c = b[i]; ::std::uint32_t cp; int len;
        if (c < 0x80)                              { cp = c; len = 1; }
        else if ((c & 0xE0) == 0xC0 && i + 1 < n && (b[i+1] & 0xC0) == 0x80)
            { cp = ((c & 0x1F) << 6) | (b[i+1] & 0x3F); len = 2; }
        else if ((c & 0xF0) == 0xE0 && i + 2 < n && (b[i+1] & 0xC0) == 0x80 && (b[i+2] & 0xC0) == 0x80)
            { cp = ((c & 0x0F) << 12) | ((b[i+1] & 0x3F) << 6) | (b[i+2] & 0x3F); len = 3; }
        else if ((c & 0xF8) == 0xF0 && i + 3 < n && (b[i+1] & 0xC0) == 0x80 && (b[i+2] & 0xC0) == 0x80 && (b[i+3] & 0xC0) == 0x80)
            { cp = ((c & 0x07) << 18) | ((b[i+1] & 0x3F) << 12) | ((b[i+2] & 0x3F) << 6) | (b[i+3] & 0x3F); len = 4; }
        else                                       { cp = c; len = 1; }   // lone/invalid byte
        d.cps.push_back(cp); d.off.push_back(i); i += (::std::size_t)len;
    }
    return d;
}

// Grapheme cluster boundaries over a decoded code-point array: returns cluster start indices
// (into cps), plus a terminal sentinel == cps.size(). UAX #29 GB3–GB13 (GB9c omitted),
// mirroring width_ref.py's graphemes().
inline ::std::vector<::std::size_t> cluster_starts(const ::std::vector<::std::uint32_t>& cps) {
    ::std::vector<::std::size_t> starts;
    ::std::size_t i = 0, n = cps.size();
    while (i < n) {
        starts.push_back(i);
        ::std::size_t j = i + 1;
        int ri = (gbp_class(cps[i]) == G_RI) ? 1 : 0;
        ::std::uint32_t prev = cps[i];
        bool pict_zwj = is_extpict(cps[i]);
        while (j < n) {
            int a = gbp_class(prev), b = gbp_class(cps[j]);
            if (a == G_CR && b == G_LF) { j += 1; prev = cps[j-1]; continue; }           // GB3
            if (a == G_Control || a == G_CR || a == G_LF ||
                b == G_Control || b == G_CR || b == G_LF) {
                break; // GB4/5
            }
            bool join;
            if (a == G_L && (b == G_L || b == G_V || b == G_LV || b == G_LVT)) {
                join = true; // GB6
            } else if ((a == G_LV || a == G_V) && (b == G_V || b == G_T)) {
                join = true; // GB7
            } else if ((a == G_LVT || a == G_T) && b == G_T) {
                join = true; // GB8
            } else if (b == G_Extend || b == G_ZWJ || b == G_SpacingMark) {
                join = true; // GB9/9a
            } else if (a == G_Prepend) {
                join = true; // GB9b
            } else if (a == G_ZWJ && is_extpict(cps[j]) && pict_zwj) {
                join = true; // GB11
            } else if (a == G_RI && b == G_RI && (ri % 2 == 1)) {
                join = true; // GB12/13
            } else {
                join = false;
            }
            if (!join) {
                break;
            }
            if (b == G_RI) {
                ri += 1;
            }
            if (is_extpict(cps[j])) {
                pict_zwj = true;
            } else if (b != G_Extend && b != G_ZWJ) {
                pict_zwj = false;
            }
            prev = cps[j]; j += 1;
        }
        i = j;
    }
    starts.push_back(n);
    return starts;
}

// Width of one cluster, given its code points (mirror width_ref.py's cluster_width()).
inline int cluster_width(const ::std::vector<::std::uint32_t>& cps, ::std::size_t a, ::std::size_t b) {
    if (b <= a) {
        return 0;
    }
    bool has_vs16 = false, has_vs15 = false;
    for (::std::size_t k = a + 1; k < b; ++k) {
        if (cps[k] == 0xFE0F) {
            has_vs16 = true;
        }
        if (cps[k] == 0xFE0E) {
            has_vs15 = true;
        }
    }
    if (has_vs16 && is_vs16base(cps[a])) {
        return 2;
    }
    if (has_vs15) {
        return 1;
    }
    if (b - a >= 2 && gbp_class(cps[a]) == G_RI) {
        return 2;
    }
    int w = cp_width(cps[a]);
    if (w == 0) { int g = gbp_class(cps[a]);
        if (g == G_Extend || g == G_ZWJ) {
            return 0;
        }
    }
    return w;
}

}  // namespace Yeet::Core::uni

namespace Yeet::Core {

// ── String surface (free functions the manifest routes) ──────────────────────────
/// Terminal display columns the string occupies (grapheme-aware; wide glyphs count 2).
inline int64_t yeet_string_display_width(const ::std::string& s) {
    uni::Decoded d = uni::decode_utf8(s);
    ::std::vector<::std::size_t> starts = uni::cluster_starts(d.cps);
    int64_t w = 0;
    for (::std::size_t k = 0; k + 1 < starts.size(); ++k) {
        w += uni::cluster_width(d.cps, starts[k], starts[k + 1]);
    }
    return w;
}
/// The string split into grapheme clusters (user-perceived characters), each as a String.
inline ::std::vector<::std::string> yeet_string_graphemes(const ::std::string& s) {
    uni::Decoded d = uni::decode_utf8(s);
    ::std::vector<::std::size_t> starts = uni::cluster_starts(d.cps);
    ::std::vector<::std::string> out;
    for (::std::size_t k = 0; k + 1 < starts.size(); ++k) {
        ::std::size_t byte_a = d.off[starts[k]];
        ::std::size_t byte_b = (starts[k+1] < d.off.size()) ? d.off[starts[k+1]] : d.nbytes;
        out.push_back(s.substr(byte_a, byte_b - byte_a));
    }
    return out;
}
/// The longest prefix whose display width is at most n columns, never splitting a cluster.
inline ::std::string yeet_string_truncated_to_width(const ::std::string& s, int64_t n) {
    if (n <= 0) {
        return ::std::string();
    }
    uni::Decoded d = uni::decode_utf8(s);
    ::std::vector<::std::size_t> starts = uni::cluster_starts(d.cps);
    int64_t w = 0;
    for (::std::size_t k = 0; k + 1 < starts.size(); ++k) {
        int cw = uni::cluster_width(d.cps, starts[k], starts[k+1]);
        if (w + cw > n) {
            return s.substr(0, d.off[starts[k]]);
        }
        w += cw;
    }
    return s;
}

}  // namespace Yeet::Core

#endif
