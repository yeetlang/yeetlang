// yeet_graphics_richtext.h — Yeet Standard Library: RichText model
// Yeet usage: import Yeet.Graphics.RichText: <names>;
//
// A renderer-free attributed-text model: a sequence of styled runs (text plus
// bold/italic/underline/strikethrough/foreground+background color/size/font).
// You build it with append* methods and hand it to a RichTextView (UI module)
// for display. Because this module has no Blend2D dependency, the model and its
// builder are fully unit-testable on their own; layout and rasterization live in
// the widget.
// SPDX-License-Identifier: GPL-3.0-or-later WITH Yeet-Runtime-Library-Exception-1.0
// Part of the Yeet Runtime Library: GPLv3 with the Yeet Runtime Library Exception
// (LICENSE.RUNTIME-EXCEPTION at the repository root). A program built with Yeet may
// include this code and be distributed under terms of its author's choice.
#pragma once

#include "yeet_core.h"
#include <string>
#include <vector>
#include <memory>
#include <cstdint>

// Yeet API breadcrumb macros — defined AFTER the includes (R3 / §5.9): yeet_core.h may #undef
// YEET_API at its end. No-ops in a normal build.
//
// Return nullability (null-safety, Option A): this module's stub sets
// "derive_ptr_nullability", so a return's nullability is carried by its C++ TYPE, not
// by a mark — a bare ::std::shared_ptr<T> return is nullable (Yeet sees `T?`); a
// ::Yeet::Core::NonNull<T> return is non-optional (`T`). create always constructs (NonNull).
#if defined(YEET_GENERATING)
  #define YEET_API           [[clang::annotate("yeet:api")]]
  #define YEET_API_AS(sel)   [[clang::annotate("yeet:api:as=" sel)]]
#else
  #define YEET_API
  #define YEET_API_AS(sel)
#endif

namespace Yeet::Graphics::RichText {

// One styled span of text. Empty color/bgColor/fontPath mean "inherit the
// view's default"; size 0 means "inherit".
struct TextRun {
    ::std::string text;
    bool bold      = false;
    bool italic    = false;
    bool underline = false;
    bool strike    = false;
    ::std::string color;      // foreground; "" = inherit
    ::std::string bgColor;    // highlight/background; "" = none
    int64_t       size = 0;   // 0 = inherit the view's font size
    ::std::string fontPath;   // "" = inherit the view's font
};

class RichText;
using RichTextPtr = ::std::shared_ptr<RichText>;

/// @lane data
class RichText : public ::Yeet::Core::rt::Homed {
public:
    ::std::vector<TextRun> _runs;
    RichText() = default;

    /// A new, empty rich-text model.
    YEET_API static ::Yeet::Core::NonNull<RichText> create() { return ::std::make_shared<RichText>(); }

    // ── builder ───────────────────────────────────────────────────────────────
    /// Append a plain (unstyled) run.
    YEET_API void append(const ::std::string& text);
    /// Append a bold run.
    YEET_API void appendBold(const ::std::string& text);
    /// Append an italic run.
    YEET_API void appendItalic(const ::std::string& text);
    /// Append a bold-italic run.
    YEET_API void appendBoldItalic(const ::std::string& text);
    /// Append an underlined run.
    YEET_API void appendUnderlined(const ::std::string& text);
    /// Append a struck-through run.
    YEET_API void appendStruck(const ::std::string& text);
    /// Append a run with the given foreground color.
    YEET_API void appendColored(const ::std::string& text, const ::std::string& color);
    /// Append a run with the given background (highlight) color.
    YEET_API_AS("appendHighlighted:background:")
    void appendHighlighted(const ::std::string& text, const ::std::string& bgColor);
    /// Append a run with full control over the common inline attributes.
    YEET_API_AS("appendRun:bold:italic:underline:strike:color:background:")
    void appendRun(const ::std::string& text, bool bold, bool italic,
                   bool underline, bool strike,
                   const ::std::string& color, const ::std::string& bgColor);
    /// Set the inline font size on the most recently appended run (0 = inherit). Raises if there is no run yet, or the size is negative.
    YEET_API void setLastSize(int64_t size);
    /// Set the inline font on the most recently appended run ("" = inherit). Raises if there is no run yet.
    YEET_API void setLastFont(const ::std::string& fontPath);
    /// Remove all runs.
    YEET_API void clear();

    // ── queries ─────────────────────────────────────────────────────────────--
    /// The number of runs.
    YEET_API int64_t       count()     const;
    /// The total length of the text across all runs, in UTF-8 bytes (as String.length counts).
    YEET_API int64_t       length()    const;
    /// The concatenated text with styling stripped.
    YEET_API ::std::string plainText() const;
    /// Whether the model has no runs.
    YEET_API bool          isEmpty()   const;

    // ── per-run accessors (an index out of range raises) ──────────────────────
    /// The text of the run at the given index. Raises if the index is out of range.
    YEET_API ::std::string textAt(int64_t i) const;
    /// Whether the run at the given index is bold. Raises if the index is out of range.
    YEET_API bool          boldAt(int64_t i) const;
    /// Whether the run at the given index is italic. Raises if the index is out of range.
    YEET_API bool          italicAt(int64_t i) const;
    /// Whether the run at the given index is underlined. Raises if the index is out of range.
    YEET_API bool          underlineAt(int64_t i) const;
    /// Whether the run at the given index is struck through. Raises if the index is out of range.
    YEET_API bool          strikeAt(int64_t i) const;
    /// The foreground color of the run at the given index; "" if inherited. Raises if the index is out of range.
    YEET_API ::std::string colorAt(int64_t i) const;
    /// The background color of the run at the given index; "" if none. Raises if the index is out of range.
    YEET_API_AS("backgroundAt:")
    ::std::string bgColorAt(int64_t i) const;
    /// The inline font size of the run at the given index; 0 if inherited. Raises if the index is out of range.
    YEET_API int64_t       sizeAt(int64_t i) const;
    /// The inline font of the run at the given index; "" if inherited. Raises if the index is out of range.
    YEET_API ::std::string fontAt(int64_t i) const;
};

}  // namespace Yeet::Graphics::RichText

// Module-local scaffolding; leave no unprefixed macro behind (contract R3).
#undef YEET_API
#undef YEET_API_AS
