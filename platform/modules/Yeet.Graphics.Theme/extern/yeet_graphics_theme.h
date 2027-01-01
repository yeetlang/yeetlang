// yeet_graphics_theme.h — Yeet Standard Library: Yeet.Graphics.Theme
// Part of the Yeet stdlib: module Yeet.Graphics.Theme. Compiles on its own after yeet_core.h.
// SPDX-License-Identifier: GPL-3.0-or-later WITH Yeet-Runtime-Library-Exception-1.0
// Part of the Yeet Runtime Library: GPLv3 with the Yeet Runtime Library Exception
// (LICENSE.RUNTIME-EXCEPTION at the repository root). A program built with Yeet may
// include this code and be distributed under terms of its author's choice.

#pragma once

#include <atomic>
#include "yeet_core.h"
#include <set>
#include <vector>
#include <string>
#include <algorithm>
#include <functional>
#include <mutex>
#include <unistd.h>   // ::access for the header-only font resolver

// Yeet API breadcrumb macros — defined AFTER the includes (R3 / §5.9): yeet_core.h is
// itself converted to marks and #undefs YEET_API at its end, so defining ours earlier
// would let that #undef remove it. No-ops in a normal build.
#if defined(YEET_GENERATING)
  #define YEET_API           [[clang::annotate("yeet:api")]]
  #define YEET_GET           [[clang::annotate("yeet:get")]]
  #define YEET_PROP          [[clang::annotate("yeet:prop")]]
#else
  #define YEET_API
  #define YEET_GET
  #define YEET_PROP
#endif

namespace Yeet::Graphics::Theme {

// ── ComponentStyle ────────────────────────────────────────────────────
class ComponentStyle {
public:
// Presence set: canonical field names that were *explicitly* set (by a
// theme/app layer or a setter). This is the linchpin for the cascade:
// merging two layers copies only the child's set keys over the parent,
// and applyRole() writes onto a widget's Style only for keys present
// here. It is what lets "" mean "explicitly transparent" rather than
// "unset", and stops an unspecified border/shadow from stomping a
// widget's own default.
::std::set<::std::string> _setKeys;
bool isSet(const ::std::string& k) const { return _setKeys.count(k) > 0; }
// Layout
YEET_PROP int64_t minWidth = 0, maxWidth = 99999;
YEET_PROP int64_t minHeight = 0, maxHeight = 99999;
/// The outer margin around the component, in pixels.
YEET_PROP int64_t margin = 0;
/// The inner padding, in pixels.
YEET_PROP int64_t paddingTop = 8, paddingRight = 12, paddingBottom = 8, paddingLeft = 12;
// Background
/// The widget's background color.
YEET_PROP ::std::string backgroundColor = "#2d3748";
/// The background color when hovered.
YEET_PROP ::std::string hoverColor      = "#3a4a5c";
/// The background color when pressed or active.
YEET_PROP ::std::string activeColor     = "#1a3a5a";
/// The background color when disabled.
YEET_PROP ::std::string disabledColor   = "#1a202c";
YEET_PROP ::std::string focusColor      = "";
// Text
/// The text color.
YEET_PROP ::std::string textColor         = "#e2e8f0";
/// The text color when hovered.
YEET_PROP ::std::string hoverTextColor    = "#ffffff";
/// The text color when disabled.
YEET_PROP ::std::string disabledTextColor = "#4a5568";
/// The font size, in points.
YEET_PROP int64_t     fontSize          = 14;
/// The font weight (CSS-like; 600 and up renders bold).
YEET_PROP int64_t     fontWeight        = 400;   // CSS-like; >= 600 selects a bold face (TEXT-1)
YEET_PROP ::std::string fontPath          = "";
// Border
/// The border color (a Top/Right/Bottom/Left shorthand expands into the four edges).
YEET_PROP ::std::string borderColor  = "";
/// The border width, in pixels.
YEET_PROP int64_t borderWidth      = 0;
/// The corner radius, in pixels.
YEET_PROP int64_t borderRadiusTL   = 4;
YEET_PROP int64_t borderRadiusTR   = 4;
YEET_PROP int64_t borderRadiusBL   = 4;
YEET_PROP int64_t borderRadiusBR   = 4;
// Gradient
/// The gradient's top color.
YEET_PROP ::std::string topColor    = "";
/// The gradient's bottom color.
YEET_PROP ::std::string bottomColor = "";
// Per-edge border colours, CSS order: Top Right Bottom Left, clockwise
// from the top. Written as a shorthand string on `borderColor`, which
// expands into these four the way `padding` expands into paddingTop etc:
//
//   "#888888"                            all four edges
//   "#fff #000"                          top/bottom, then left/right
//   "#fff #000 #000 #fff"                full TRBL — a raised bevel
//   "#888 #888 none #888"                open at the bottom (a tab)
//
// `none` on an edge means no stroke there. There is no separate bevel
// system any more: four differing colours ARE a bevel, and one colour is
// a plain outline. borderColorInner* is the second ring, for the double
// bevel that 3D-look themes use.
YEET_PROP ::std::string borderColorTop    = "";
YEET_PROP ::std::string borderColorRight  = "";
YEET_PROP ::std::string borderColorBottom = "";
YEET_PROP ::std::string borderColorLeft   = "";
YEET_PROP ::std::string borderColorInnerTop    = "";
YEET_PROP ::std::string borderColorInnerRight  = "";
YEET_PROP ::std::string borderColorInnerBottom = "";
YEET_PROP ::std::string borderColorInnerLeft   = "";
// Shadow
/// The drop-shadow color.
YEET_PROP ::std::string shadowColor   = "";
/// The drop-shadow blur radius, in pixels.
YEET_PROP int64_t     shadowBlur    = 0;
/// The drop-shadow horizontal offset, in pixels.
YEET_PROP int64_t     shadowOffsetX = 0;
/// The drop-shadow vertical offset, in pixels.
YEET_PROP int64_t     shadowOffsetY = 0;
// Accent
/// The accent color (focus rings, selected state, highlights).
YEET_PROP ::std::string accentColor = "#4299e1";
// The recessed area a control sits IN, as opposed to the control itself: a
// checkbox box, a slider channel, a scroll well. Distinct from
// backgroundColor, which is the widget's whole row. Empty = the widget keeps
// whatever it did before this key existed.
YEET_PROP ::std::string wellColor = "";
// Populated from the `wellColor` shorthand when it carries TWO colours.
// Both empty = flat fill using wellColor above.
YEET_PROP ::std::string wellColorTop = "";
YEET_PROP ::std::string wellColorBottom = "";
// Slider geometry. 0 == "auto": the widget keeps its historical behaviour
// (thumb radius = half the cross-axis minus 2, track = a fifth of the
// cross-axis). Set either to take explicit control. thumbRadius is clamped
// to the auto value so a knob can never outgrow its widget.
// Space between tab headers. TabView hand-draws its strip rather than
// using the container layout, so the container's _gap never reaches it —
// this is the tab strip's own spacing.
YEET_PROP int64_t headerGap      = 2;
YEET_PROP int64_t thumbRadius    = 0;
YEET_PROP int64_t trackThickness = 0;

// Setters
/// Set the minimum width.
YEET_API void setMinWidth(int64_t v) { minWidth = v; }
/// Set the maximum width.
YEET_API void setMaxWidth(int64_t v) { maxWidth = v; }
/// Set the minimum height.
YEET_API void setMinHeight(int64_t v) { minHeight = v; }
/// Set the maximum height.
YEET_API void setMaxHeight(int64_t v) { maxHeight = v; }
/// Set the outer margin.
YEET_API void setMargin(int64_t v) { margin = v; }
/// Set the top padding.
YEET_API void setPaddingTop(int64_t v) { paddingTop = v; }
/// Set the right padding.
YEET_API void setPaddingRight(int64_t v) { paddingRight = v; }
/// Set the bottom padding.
YEET_API void setPaddingBottom(int64_t v) { paddingBottom = v; }
/// Set the left padding.
YEET_API void setPaddingLeft(int64_t v) { paddingLeft = v; }
/// Set the background color.
YEET_API void setBackgroundColor(const ::std::string& v) { backgroundColor = v; }
/// Set the background color when hovered.
YEET_API void setHoverColor(const ::std::string& v) { hoverColor = v; }
/// Set the background color when pressed or active.
YEET_API void setActiveColor(const ::std::string& v) { activeColor = v; }
/// Set the background color when disabled.
YEET_API void setDisabledColor(const ::std::string& v) { disabledColor = v; }
/// Set the focus-ring color.
YEET_API void setFocusColor(const ::std::string& v) { focusColor = v; }
/// Set the text color.
YEET_API void setTextColor(const ::std::string& v) { textColor = v; }
/// Set the text color when hovered.
YEET_API void setHoverTextColor(const ::std::string& v) { hoverTextColor = v; }
/// Set the text color when disabled.
YEET_API void setDisabledTextColor(const ::std::string& v) { disabledTextColor = v; }
/// Set the font size, in points.
YEET_API void setFontSize(int64_t v) { fontSize = v; }
/// Set the font weight (CSS-like; 600 or more selects a bold face).
YEET_API void setFontWeight(int64_t v) { fontWeight = v; }
/// Set an explicit font file path.
YEET_API void setFontPath(const ::std::string& v) { fontPath = v; }
/// Set the border color (a Top/Right/Bottom/Left shorthand expands into the four edges).
YEET_API void setBorderColor(const ::std::string& v) { borderColor = v; }
/// Set the border width.
YEET_API void setBorderWidth(int64_t v) { borderWidth = v; }
/// Set the top-left corner radius.
YEET_API void setBorderRadiusTL(int64_t v) { borderRadiusTL = v; }
/// Set the top-right corner radius.
YEET_API void setBorderRadiusTR(int64_t v) { borderRadiusTR = v; }
/// Set the bottom-left corner radius.
YEET_API void setBorderRadiusBL(int64_t v) { borderRadiusBL = v; }
/// Set the bottom-right corner radius.
YEET_API void setBorderRadiusBR(int64_t v) { borderRadiusBR = v; }
/// Set the gradient's top color.
YEET_API void setTopColor(const ::std::string& v) { topColor = v; }
/// Set the gradient's bottom color.
YEET_API void setBottomColor(const ::std::string& v) { bottomColor = v; }
/// Set the drop-shadow color.
YEET_API void setShadowColor(const ::std::string& v) { shadowColor = v; }
/// Set the drop-shadow blur radius.
YEET_API void setShadowBlur(int64_t v) { shadowBlur = v; }
/// Set the drop-shadow horizontal offset.
YEET_API void setShadowOffsetX(int64_t v) { shadowOffsetX = v; }
/// Set the drop-shadow vertical offset.
YEET_API void setShadowOffsetY(int64_t v) { shadowOffsetY = v; }
/// Set the accent color.
YEET_API void setAccentColor(const ::std::string& v) { accentColor = v; }
void setWellColor(const ::std::string& v) { wellColor = v; }
void setWellColorTop(const ::std::string& v) { wellColorTop = v; }
void setWellColorBottom(const ::std::string& v) { wellColorBottom = v; }
/// Set the top-edge border color.
YEET_API void setBorderColorTop(const ::std::string& v)    { borderColorTop = v; }
/// Set the right-edge border color.
YEET_API void setBorderColorRight(const ::std::string& v)  { borderColorRight = v; }
/// Set the bottom-edge border color.
YEET_API void setBorderColorBottom(const ::std::string& v) { borderColorBottom = v; }
/// Set the left-edge border color.
YEET_API void setBorderColorLeft(const ::std::string& v)   { borderColorLeft = v; }
/// Set the inner-ring top border color (the second ring of a double bevel).
YEET_API void setBorderColorInnerTop(const ::std::string& v)    { borderColorInnerTop = v; }
/// Set the inner-ring right border color (the second ring of a double bevel).
YEET_API void setBorderColorInnerRight(const ::std::string& v)  { borderColorInnerRight = v; }
/// Set the inner-ring bottom border color (the second ring of a double bevel).
YEET_API void setBorderColorInnerBottom(const ::std::string& v) { borderColorInnerBottom = v; }
/// Set the inner-ring left border color (the second ring of a double bevel).
YEET_API void setBorderColorInnerLeft(const ::std::string& v)   { borderColorInnerLeft = v; }
/// Set the spacing between tab headers.
YEET_API void setHeaderGap(int64_t v) { headerGap = v; }
/// Set the slider thumb radius (0 = auto).
YEET_API void setThumbRadius(int64_t v) { thumbRadius = v; }
/// Set the slider track thickness (0 = auto).
YEET_API void setTrackThickness(int64_t v) { trackThickness = v; }

/// Set all four corner radii at once.
YEET_API void setBorderRadius(int64_t r) { borderRadiusTL = borderRadiusTR = borderRadiusBL = borderRadiusBR = r; }
/// Set all four paddings at once.
YEET_API void setPadding(int64_t p) { paddingTop = paddingRight = paddingBottom = paddingLeft = p; }
/// Set the left and right padding at once.
YEET_API void setPaddingH(int64_t p) { paddingLeft = paddingRight = p; }
/// Set the top and bottom padding at once.
YEET_API void setPaddingV(int64_t p) { paddingTop  = paddingBottom = p; }
};

// ── ThemeRegistry ─────────────────────────────────────────────────────
// All ThemeRegistry selectors route through the instance()/editing() singletons
// (some multi-statement), so they can't be derived from marks — the stub's `sugar`
// owns them verbatim. The class is unmarked here; it reaches `exports` as a sugar
// receiver type.
class ThemeRegistry {
public:
::std::unordered_map<::std::string, ComponentStyle> _styles;
// Design tokens for the currently-loaded theme ($tokens block). Maps a
// token name to its RAW value text (e.g. "accent" -> "\"#38bdf8\"", or
// "gap" -> "8"). Cleared and repopulated on every loadFromString.
::std::unordered_map<::std::string, ::std::string> _tokens;
// The `fontPath` of this registry's `window` role, or "". A theme may name its default
// font that way as well as with a top-level "defaultFont": the window is what everything
// is drawn in, so its font is the default for all text whose role names none. Loading
// into the ACTIVE registry puts it in the default-font slot (setDefaultFontPath) unless
// the theme has a "defaultFont" entry, which wins. Set by every load; a path that is not
// absolute is taken from the theme file's own folder (loadFromFile), so a theme can ship
// its font beside it.
::std::string _fontPath;
/// The font file the active theme's `window` role names, or "" when it names none.
static const ::std::string& themeFontPath() { return instance()._fontPath; }

    static ThemeRegistry& instance();
// Separate registry for the theme being edited in ThemeBuilder.
// loadFromFile/loadFromString on this instance never touches the app UI.
    static ThemeRegistry& editing();

// Minimal JSON parser — reads a flat object { "key": value, ... }
// Supports string values (quoted) and numeric values.
    static ::std::string _trim(const ::std::string& s);

    void _applyProp(ComponentStyle& cs, const ::std::string& key, const ::std::string& raw);

/// Removes all loaded styles from the active registry.
static void clearStyles();
    // ── The default font ───────────────────────────────────────────
    /// Sets the font file used for all text whose role names no `fontPath` — the widgets and every `drawText`. Bold text uses the file's `-Bold` sibling. The empty string goes back to the built-in font. A theme can name it too, with a top-level `"defaultFont": "/path/Font.ttf"`; loading a theme REPLACES it (a theme without the entry clears it), so call this after `loadFromString:`.
    static void setDefaultFont(const ::std::string& path);
    /// The default font file set by the theme or by `setDefaultFont:` (empty: the built-in font).
    static ::std::string defaultFont();
// clearStyles is STATIC and clears the ACTIVE registry whatever
// it is called on — so `editing().clearStyles()`, which is how loadEditingFromFile:
// began, wiped the running application's theme every time a theme was opened for
// editing. This one clears the registry it is called on.
void clearOwnStyles() { _styles.clear(); _tokens.clear(); _fontPath.clear(); }
    // ── Strict mode ────────────────
    // Loading is tolerant by design: a theme file that is missing, a key nobody knows,
    // a value of the wrong kind and text that is not a theme at all are each passed
    // over, so that a program still starts with a damaged theme. That is the default.
    // With strict mode on, each of those raises instead — for development, for a
    // theme editor, for a test that a shipped theme is sound. A strict load that
    // raises leaves the registry exactly as it was.
    /// Turn strict theme loading on or off (off by default). When on, `loadFromFile:` and `loadFromString:` raise for a missing or unreadable file, malformed text, an unknown property, a value of the wrong kind, an `extends` of a role that is not defined (or a cycle), and a `$token` that is not defined — and a load that raises changes nothing. When off, each of those is passed over.
    static void setStrict(bool on) { _strictFlag().store(on); }
    /// True if strict theme loading is on.
    static bool isStrict() { return _strictFlag().load(); }
    static ::std::atomic<bool>& _strictFlag() { static ::std::atomic<bool> f{false}; return f; }
    // The problems a strict load would raise for, in order (empty: none). Loads nothing.
    static ::std::vector<::std::string> problemsIn(const ::std::string& src);

    /// Loads and applies theme styles from a source string, replacing the current styles.
    void loadFromString(const ::std::string& src);
    /// Loads and applies theme styles from a file, replacing the current styles.
    void loadFromFile(const ::std::string& path);
    // What `loadEditingFromFile:` does: this registry becomes the file's theme. Tolerant:
    // a file that cannot be read leaves it empty (as it always did). Strict: the load
    // raises before anything is changed.
    /// Loads a theme file into the editing registry, replacing its styles; the live theme is not touched.
    void replaceFromFile(const ::std::string& path) { if (!isStrict()) clearOwnStyles(); loadFromFile(path); }

    /// The resolved component style for a role.
    ComponentStyle styleFor(const ::std::string& role) const;

/// True when a style is defined for the role.
bool hasRole(const ::std::string& role) const {
return _styles.count(role) > 0;
}
};

// ── TEXT-1: font-weight → font-file resolution (Blend2D-free, unit-testable) ───
// Bold is realized by selecting a bold font *file* (Blend2D does not synthesize
// bold from a regular face). These are pure helpers so the selection logic can
// be tested without the renderer.
//
// fontWeightIsBold: a CSS-style threshold (>= 600 is bold).
bool fontWeightIsBold(int64_t weight);   // defined in theme.cpp

// defaultFontCandidates and resolveFontPath are INLINE (header-only) on purpose:
// they compile into every translation unit that uses them, so they never depend
// on a separately-compiled theme.cpp object. (A refreshed header against a stale
// theme.cpp object otherwise produces "undefined reference to resolveFontPath".)
namespace detail {
inline bool _font_file_exists(const ::std::string& p) {
    return !p.empty() && ::access(p.c_str(), F_OK) == 0;
}
// Style tokens to try for a (bold, italic) combination, best match first.
inline ::std::vector<::std::string> _variant_tokens(bool bold, bool italic) {
    if (bold && italic) return {"BoldItalic", "BoldOblique"};
    if (bold)           return {"Bold"};
    if (italic)         return {"Italic", "Oblique"};
    return {"Regular"};
}
// An existing variant sibling of `path` for (bold, italic), or `path` if none.
// Handles "<base>-Regular.ext"/"<base>-Roman.ext" -> "<base>-<Token>.ext" and
// "<base>.ext" -> "<base>-<Token>.ext" / "<base><Token>.ext".
inline ::std::string _variant_sibling(const ::std::string& path, bool bold, bool italic) {
    if (!bold && !italic) return path;
    auto slash = path.find_last_of('/');
    ::std::string dir  = (slash == ::std::string::npos) ? ::std::string() : path.substr(0, slash + 1);
    ::std::string name = (slash == ::std::string::npos) ? path : path.substr(slash + 1);
    auto dot = name.find_last_of('.');
    ::std::string base = (dot == ::std::string::npos) ? name : name.substr(0, dot);
    ::std::string ext  = (dot == ::std::string::npos) ? ::std::string() : name.substr(dot);
    for (const auto& tok : _variant_tokens(bold, italic)) {
        ::std::vector<::std::string> bases;
        for (const char* word : {"Regular", "regular", "Roman"}) {
            auto rp = base.find(word);
            if (rp != ::std::string::npos) {
                ::std::string b = base; b.replace(rp, ::std::string(word).size(), tok); bases.push_back(b);
            }
        }
        bases.push_back(base + "-" + tok);
        bases.push_back(base + tok);
        for (const auto& b : bases) {
            ::std::string cand = dir + b + ext;
            if (_font_file_exists(cand)) return cand;
        }
    }
    return path;  // graceful: no variant on disk -> keep the given file
}
}  // namespace detail

// ── The theme's default font ─────────────────────────────────────
// One font file for all text that no role gives a `fontPath` of its own: the widgets, and
// every drawText / textWidth a program calls itself. A theme names it at its top level —
//     { "defaultFont": "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf", "button": { … } }
// — and loading that theme into the active registry sets it; a theme without the entry
// goes back to the built-in list below (monospace first). Bold and italic come from the
// file's siblings (`-Bold`, `-Oblique`, …), as for a role's fontPath. Empty = not set.
// A path that is not a file on this machine is ignored where the font is loaded, and the
// built-in list is used, so text is never left undrawn for want of a font.
namespace detail {
inline ::std::mutex& _default_font_mu() { static ::std::mutex m; return m; }
inline ::std::string& _default_font_slot() { static ::std::string s; return s; }
}  // namespace detail
inline void setDefaultFontPath(const ::std::string& path) {
    ::std::lock_guard<::std::mutex> lk(detail::_default_font_mu());
    detail::_default_font_slot() = path;
}
inline ::std::string defaultFontPath() {
    ::std::lock_guard<::std::mutex> lk(detail::_default_font_mu());
    return detail::_default_font_slot();
}

inline void ThemeRegistry::setDefaultFont(const ::std::string& path) { setDefaultFontPath(path); }
inline ::std::string ThemeRegistry::defaultFont() { return defaultFontPath(); }

// defaultFontCandidates: ordered fallback font files for the built-in default,
// for a (bold, italic) combination, degrading toward the regular files so a
// missing variant renders as the nearest available face, never nothing.
inline ::std::vector<::std::string> defaultFontCandidates(bool bold, bool italic = false) {
    static const ::std::vector<::std::string> regular = {
        "/usr/share/fonts/truetype/dejavu/DejaVuSansMono.ttf",
        "/usr/share/fonts/TTF/DejaVuSansMono.ttf",
        "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf",
        "/usr/share/fonts/TTF/DejaVuSans.ttf",
        "/usr/share/fonts/truetype/liberation/LiberationMono-Regular.ttf",
        "/usr/share/fonts/truetype/liberation/LiberationSans-Regular.ttf",
        "/System/Library/Fonts/Menlo.ttc",
        "/System/Library/Fonts/Helvetica.ttc",
    };
    if (!bold && !italic) return regular;
    ::std::vector<::std::string> out;
    auto add = [&](::std::initializer_list<const char*> v) { for (auto* s : v) out.push_back(s); };
    if (bold && italic) add({
        "/usr/share/fonts/truetype/dejavu/DejaVuSansMono-BoldOblique.ttf",
        "/usr/share/fonts/truetype/dejavu/DejaVuSans-BoldOblique.ttf",
        "/usr/share/fonts/truetype/liberation/LiberationMono-BoldItalic.ttf",
        "/usr/share/fonts/truetype/liberation/LiberationSans-BoldItalic.ttf",
    });
    if (bold) add({
        "/usr/share/fonts/truetype/dejavu/DejaVuSansMono-Bold.ttf",
        "/usr/share/fonts/truetype/dejavu/DejaVuSans-Bold.ttf",
        "/usr/share/fonts/truetype/liberation/LiberationMono-Bold.ttf",
        "/usr/share/fonts/truetype/liberation/LiberationSans-Bold.ttf",
    });
    if (italic) add({
        "/usr/share/fonts/truetype/dejavu/DejaVuSansMono-Oblique.ttf",
        "/usr/share/fonts/truetype/dejavu/DejaVuSans-Oblique.ttf",
        "/usr/share/fonts/truetype/liberation/LiberationMono-Italic.ttf",
        "/usr/share/fonts/truetype/liberation/LiberationSans-Italic.ttf",
    });
    out.insert(out.end(), regular.begin(), regular.end());  // final degrade to regular
    return out;
}

// resolveFontPath: the actual file to load for (userPath, weight, italic).
//   regular & upright       -> userPath unchanged ("" => use defaultFontCandidates)
//   styled + empty userPath -> "" (caller uses defaultFontCandidates(bold, italic))
//   styled + explicit font  -> an existing variant sibling (Bold/Italic/BoldItalic,
//                              also -Oblique naming) if present, else userPath.
//   empty userPath + a theme default font -> as if userPath were that font
inline ::std::string resolveFontPath(const ::std::string& userPath, int64_t weight, bool italic = false) {
    bool bold = fontWeightIsBold(weight);
    if (userPath.empty()) {
        const ::std::string themed = defaultFontPath();
        if (themed.empty() || !detail::_font_file_exists(themed)) return "";   // the built-in candidates(bold, italic)
        return (!bold && !italic) ? themed : detail::_variant_sibling(themed, bold, italic);
    }
    if (!bold && !italic) return userPath;     // upright regular
    return detail::_variant_sibling(userPath, bold, italic);
}

}  // namespace Yeet::Graphics::Theme

// Module-local scaffolding; leave no unprefixed macro behind (contract R3).
#undef YEET_API
#undef YEET_GET
#undef YEET_PROP
