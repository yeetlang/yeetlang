// yeet_graphics_richtext.cpp — RichText attributed-text model (renderer-free).
// SPDX-License-Identifier: GPL-3.0-or-later WITH Yeet-Runtime-Library-Exception-1.0
// Part of the Yeet Runtime Library: GPLv3 with the Yeet Runtime Library Exception
// (LICENSE.RUNTIME-EXCEPTION at the repository root). A program built with Yeet may
// include this code and be distributed under terms of its author's choice.
#include "yeet_graphics_richtext.h"

namespace Yeet::Graphics::RichText {

namespace {
// Owner's decision,  (P4, fail loudly): an index that names no run raises, as
// `Array at:` does. These accessors used to answer "", false or 0 — which is also what a
// real run can hold, so a loop that ran one past the end read a plausible run that was
// not there.
const TextRun& _run_at(const ::std::vector<TextRun>& runs, int64_t i, const char* who) {
    if (i < 0 || i >= (int64_t)runs.size())
        throw ::Yeet::Core::Exception(::std::string("RichText ") + who + ": index " + ::std::to_string(i)
            + " is out of range (the text has " + ::std::to_string(runs.size())
            + (runs.size() == 1 ? " run)" : " runs)"));
    return runs[(size_t)i];
}
}  // namespace

void RichText::append(const ::std::string& text) {
    TextRun r; r.text = text; _runs.push_back(r);
}
void RichText::appendBold(const ::std::string& text) {
    TextRun r; r.text = text; r.bold = true; _runs.push_back(r);
}
void RichText::appendItalic(const ::std::string& text) {
    TextRun r; r.text = text; r.italic = true; _runs.push_back(r);
}
void RichText::appendBoldItalic(const ::std::string& text) {
    TextRun r; r.text = text; r.bold = true; r.italic = true; _runs.push_back(r);
}
void RichText::appendUnderlined(const ::std::string& text) {
    TextRun r; r.text = text; r.underline = true; _runs.push_back(r);
}
void RichText::appendStruck(const ::std::string& text) {
    TextRun r; r.text = text; r.strike = true; _runs.push_back(r);
}
void RichText::appendColored(const ::std::string& text, const ::std::string& color) {
    TextRun r; r.text = text; r.color = color; _runs.push_back(r);
}
void RichText::appendHighlighted(const ::std::string& text, const ::std::string& bgColor) {
    TextRun r; r.text = text; r.bgColor = bgColor; _runs.push_back(r);
}
void RichText::appendRun(const ::std::string& text, bool bold, bool italic,
                         bool underline, bool strike,
                         const ::std::string& color, const ::std::string& bgColor) {
    TextRun r;
    r.text = text; r.bold = bold; r.italic = italic;
    r.underline = underline; r.strike = strike; r.color = color; r.bgColor = bgColor;
    _runs.push_back(r);
}
void RichText::setLastSize(int64_t size) {
    if (_runs.empty()) throw ::Yeet::Core::Exception("RichText setLastSize: there is no run yet to apply it to (append one first)");
    if (size < 0) throw ::Yeet::Core::Exception("RichText setLastSize: " + ::std::to_string(size) + " is not a size (0 inherits the surrounding size)");
    _runs.back().size = size;
}
void RichText::setLastFont(const ::std::string& fontPath) {
    if (_runs.empty()) throw ::Yeet::Core::Exception("RichText setLastFont: there is no run yet to apply it to (append one first)");
    _runs.back().fontPath = fontPath;
}
void RichText::clear() { _runs.clear(); }

int64_t RichText::count() const { return (int64_t)_runs.size(); }
bool    RichText::isEmpty() const { return _runs.empty(); }
int64_t RichText::length() const {
    int64_t n = 0;
    for (const auto& r : _runs) n += (int64_t)r.text.size();
    return n;
}
::std::string RichText::plainText() const {
    ::std::string out;
    for (const auto& r : _runs) out += r.text;
    return out;
}

::std::string RichText::textAt(int64_t i) const      { return _run_at(_runs, i, "textAt").text; }
bool          RichText::boldAt(int64_t i) const      { return _run_at(_runs, i, "boldAt").bold; }
bool          RichText::italicAt(int64_t i) const    { return _run_at(_runs, i, "italicAt").italic; }
bool          RichText::underlineAt(int64_t i) const { return _run_at(_runs, i, "underlineAt").underline; }
bool          RichText::strikeAt(int64_t i) const    { return _run_at(_runs, i, "strikeAt").strike; }
::std::string RichText::colorAt(int64_t i) const     { return _run_at(_runs, i, "colorAt").color; }
::std::string RichText::bgColorAt(int64_t i) const   { return _run_at(_runs, i, "backgroundAt").bgColor; }
int64_t       RichText::sizeAt(int64_t i) const      { return _run_at(_runs, i, "sizeAt").size; }
::std::string RichText::fontAt(int64_t i) const      { return _run_at(_runs, i, "fontAt").fontPath; }

}  // namespace Yeet::Graphics::RichText
