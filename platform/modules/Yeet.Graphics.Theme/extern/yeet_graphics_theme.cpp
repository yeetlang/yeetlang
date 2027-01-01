// yeet_graphics_theme.cpp
// SPDX-License-Identifier: GPL-3.0-or-later WITH Yeet-Runtime-Library-Exception-1.0
// Part of the Yeet Runtime Library: GPLv3 with the Yeet Runtime Library Exception
// (LICENSE.RUNTIME-EXCEPTION at the repository root). A program built with Yeet may
// include this code and be distributed under terms of its author's choice.
#include "yeet_graphics_theme.h"
#include <vector>
#include <cerrno>
#include <cstring>
#include <unordered_set>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>   // access() for font-file existence checks (TEXT-1)

namespace Yeet::Graphics::Theme {

ThemeRegistry& ThemeRegistry::instance() {
static ThemeRegistry inst;
return inst;
}

ThemeRegistry& ThemeRegistry::editing() {
static ThemeRegistry ed;
return ed;
}

::std::string ThemeRegistry::_trim(const ::std::string& s) {
size_t a = s.find_first_not_of(" \t\r\n");
size_t b = s.find_last_not_of(" \t\r\n");
return (a == ::std::string::npos) ? "" : s.substr(a, b - a + 1);
}

// Split a CSS-style box shorthand into Top / Right / Bottom / Left.
// Values are whitespace separated (commas tolerated, since a quoted value
// survives the scanner either way). CSS expansion rules:
//   1 value  -> all four
//   2 values -> top+bottom, then left+right
//   3 values -> top, then left+right, then bottom
//   4 values -> T R B L, clockwise from the top
// "none" (or an empty slot) means no stroke on that edge.
static void _splitTRBL(const ::std::string& in, ::std::string out[4]) {
    ::std::vector<::std::string> parts;
    ::std::string cur;
    for (char c : in) {
        if (c == ' ' || c == '\t' || c == ',') { if (!cur.empty()) { parts.push_back(cur); cur.clear(); } }
        else cur += c;
    }
    if (!cur.empty()) parts.push_back(cur);
    for (auto& v : parts) if (v == "none" || v == "null") v.clear();
    switch (parts.size()) {
        case 0: out[0]=out[1]=out[2]=out[3]=""; break;
        case 1: out[0]=out[1]=out[2]=out[3]=parts[0]; break;
        case 2: out[0]=out[2]=parts[0]; out[1]=out[3]=parts[1]; break;
        case 3: out[0]=parts[0]; out[1]=out[3]=parts[1]; out[2]=parts[2]; break;
        default: out[0]=parts[0]; out[1]=parts[1]; out[2]=parts[2]; out[3]=parts[3]; break;
    }
}

// Split a one-or-two colour shorthand. ONE value means a flat fill and leaves
// the pair empty; TWO mean a vertical gradient, first=top second=bottom.
// Deliberately NOT _splitTRBL: that applies CSS box semantics, where "A B"
// means top AND bottom are both A — correct for a border, wrong for a ramp.
static void _splitPair(const ::std::string& in, ::std::string& first, ::std::string& second) {
    ::std::vector<::std::string> parts;
    ::std::string cur;
    for (char c : in) {
        if (c == ' ' || c == '\t' || c == ',') { if (!cur.empty()) { parts.push_back(cur); cur.clear(); } }
        else cur += c;
    }
    if (!cur.empty()) parts.push_back(cur);
    for (auto& v : parts) if (v == "none" || v == "null") v.clear();
    first.clear(); second.clear();
    if (parts.size() >= 1) first  = parts[0];
    if (parts.size() >= 2) second = parts[1];
}

// Strict mode (TH-6): while a load is being checked, the places that pass over a problem
// also note it here. Null in an ordinary load.
static thread_local ::std::vector<::std::string>* t_problems = nullptr;
static thread_local const ::std::string* t_role = nullptr;
static void _problem(const ::std::string& what) {
    if (!t_problems || t_problems->size() >= 64) return;
    t_problems->push_back(t_role ? ("role \"" + *t_role + "\": " + what) : what);
}

void ThemeRegistry::_applyProp(ComponentStyle& cs, const ::std::string& key, const ::std::string& raw) {
::std::string val = _trim(raw);
// Strip quotes for string values
::std::string sval = val;
if (sval.size() >= 2 && sval.front() == '"' && sval.back() == '"')
    sval = sval.substr(1, sval.size() - 2);
int64_t ival = 0;
bool is_num = !val.empty() && (::std::isdigit((unsigned char)val[0]) || val[0] == '-');
// Guard the conversion: a malformed numeric value must not throw and tear
// down a whole theme load. On failure we leave the key unset.
if (is_num) { try { ival = ::std::stoll(val); } catch (...) { _problem("\"" + key + "\": " + val.substr(0, 40) + " is not a number that can be read"); return; } }
// a value that is not a number, for a property that is one —
// "fontSize": "big", "padding": true — used to SET the property to 0 (ival's initial
// value), and mark it set: text of size zero, with nothing said. It is dropped, the same
// way a number too large to read is dropped above: the property keeps what it had.
static const ::std::unordered_set<::std::string> kNumeric = {
    "minWidth", "maxWidth", "minHeight", "maxHeight", "margin",
    "paddingTop", "paddingRight", "paddingBottom", "paddingLeft",
    "fontSize", "fontWeight", "borderWidth",
    "borderRadiusTL", "borderRadiusTR", "borderRadiusBL", "borderRadiusBR",
    "shadowBlur", "shadowOffsetX", "shadowOffsetY",
    "headerGap", "thumbRadius", "trackThickness",
    "padding", "paddingH", "paddingV", "borderRadius",
};
if (!is_num && kNumeric.count(key)) { _problem("\"" + key + "\" takes a number, not " + val.substr(0, 40)); return; }

bool matched = true;
if      (key == "backgroundColor")    cs.setBackgroundColor(sval);
else if (key == "hoverColor")         cs.setHoverColor(sval);
else if (key == "activeColor")        cs.setActiveColor(sval);
else if (key == "disabledColor")      cs.setDisabledColor(sval);
else if (key == "focusColor")         cs.setFocusColor(sval);
else if (key == "textColor")          cs.setTextColor(sval);
else if (key == "hoverTextColor")     cs.setHoverTextColor(sval);
else if (key == "disabledTextColor")  cs.setDisabledTextColor(sval);
else if (key == "fontPath")           cs.setFontPath(sval);
else if (key == "borderColor")        { ::std::string e[4]; _splitTRBL(sval, e);
                                        cs.setBorderColorTop(e[0]);    cs.setBorderColorRight(e[1]);
                                        cs.setBorderColorBottom(e[2]); cs.setBorderColorLeft(e[3]);
                                        cs.setBorderColor(e[0]); }   // representative, for uniform strokes
else if (key == "topColor")           cs.setTopColor(sval);
else if (key == "bottomColor")        cs.setBottomColor(sval);
else if (key == "shadowColor")        cs.setShadowColor(sval);
else if (key == "accentColor")        cs.setAccentColor(sval);
else if (key == "wellColor")          { ::std::string a, b; _splitPair(sval, a, b);
                                        cs.setWellColorTop(b.empty() ? ::std::string() : a);
                                        cs.setWellColorBottom(b);
                                        cs.setWellColor(a); }  // representative, for the flat fill
else if (key == "minWidth")           cs.setMinWidth(ival);
else if (key == "maxWidth")           cs.setMaxWidth(ival);
else if (key == "minHeight")          cs.setMinHeight(ival);
else if (key == "maxHeight")          cs.setMaxHeight(ival);
else if (key == "margin")             cs.setMargin(ival);
else if (key == "paddingTop")         cs.setPaddingTop(ival);
else if (key == "paddingRight")       cs.setPaddingRight(ival);
else if (key == "paddingBottom")      cs.setPaddingBottom(ival);
else if (key == "paddingLeft")        cs.setPaddingLeft(ival);
else if (key == "fontSize")           cs.setFontSize(ival);
else if (key == "fontWeight")         cs.setFontWeight(ival);
else if (key == "borderWidth")        cs.setBorderWidth(ival);
else if (key == "borderRadiusTL")     cs.setBorderRadiusTL(ival);
else if (key == "borderRadiusTR")     cs.setBorderRadiusTR(ival);
else if (key == "borderRadiusBL")     cs.setBorderRadiusBL(ival);
else if (key == "borderRadiusBR")     cs.setBorderRadiusBR(ival);
else if (key == "shadowBlur")         cs.setShadowBlur(ival);
else if (key == "shadowOffsetX")      cs.setShadowOffsetX(ival);
else if (key == "shadowOffsetY")      cs.setShadowOffsetY(ival);
else if (key == "borderColorInner")   { ::std::string e[4]; _splitTRBL(sval, e);
                                        cs.setBorderColorInnerTop(e[0]);   cs.setBorderColorInnerRight(e[1]);
                                        cs.setBorderColorInnerBottom(e[2]); cs.setBorderColorInnerLeft(e[3]); }
else if (key == "borderColorTop")     cs.setBorderColorTop(sval);
else if (key == "borderColorRight")   cs.setBorderColorRight(sval);
else if (key == "borderColorBottom")  cs.setBorderColorBottom(sval);
else if (key == "borderColorLeft")    cs.setBorderColorLeft(sval);
else if (key == "headerGap")          cs.setHeaderGap(ival);
else if (key == "thumbRadius")        cs.setThumbRadius(ival);
else if (key == "trackThickness")     cs.setTrackThickness(ival);
// Convenience shorthands — set multiple underlying fields at once.
else if (key == "padding")            cs.setPadding(ival);
else if (key == "paddingH")           cs.setPaddingH(ival);
else if (key == "paddingV")           cs.setPaddingV(ival);
else if (key == "borderRadius")       cs.setBorderRadius(ival);
else matched = false;  // unknown key — phase 4 will route these to _extra

if (!matched) { _problem("unknown property \"" + key.substr(0, 60) + "\""); return; }

// Record the *canonical* field(s) this key touched. Shorthands expand to
// their constituent fields so a later layer can override one side/corner
// and the merge stays per-field correct.
static const ::std::unordered_map<::std::string, ::std::vector<const char*>> kExpand = {
    {"padding",      {"paddingTop", "paddingRight", "paddingBottom", "paddingLeft"}},
    {"paddingH",     {"paddingLeft", "paddingRight"}},
    {"paddingV",     {"paddingTop", "paddingBottom"}},
    {"borderRadius", {"borderRadiusTL", "borderRadiusTR", "borderRadiusBL", "borderRadiusBR"}},
    {"borderColor",  {"borderColor", "borderColorTop", "borderColorRight",
                      "borderColorBottom", "borderColorLeft"}},
    {"borderColorInner", {"borderColorInnerTop", "borderColorInnerRight",
                          "borderColorInnerBottom", "borderColorInnerLeft"}},
    // Gotcha: a shorthand missing from this table parses cleanly and lands
    // nowhere, because _setKeys records the key AS WRITTEN and the cascade
    // only copies fields it finds here.
    {"wellColor",    {"wellColor", "wellColorTop", "wellColorBottom"}},
};
auto exp = kExpand.find(key);
if (exp != kExpand.end()) { for (auto f : exp->second) cs._setKeys.insert(f); }
else cs._setKeys.insert(key);
}

void ThemeRegistry::loadFromString(const ::std::string& src) {
// Parse JSON: { "$tokens": {..}, "roleName": { "extends": "base", "prop": v, ... }, ... }
// Two phases: (1) collect raw roles, tokens, and extends links; (2) resolve
// token refs + flatten extends chains, materializing one flat ComponentStyle
// per role. Resolution happens here so styleFor()/applyRole() stay flat.
// Roles are REPLACED, not merged. Without this clear, a role the incoming
// theme does not define keeps the outgoing theme's values: switch blendy ->
// warm and the file dialog kept blendy's grey body, because warm had no
// fileDialog role to overwrite it with. _tokens was already cleared here; the
// styles map was not, so the leak was invisible for as long as every theme
// happened to define the same role set.
//
// This also makes optional roles sound. fileDialog/fileIcon/buttonGroup all
// rely on "absent role -> use a fallback", and an absent role that still holds
// the last theme's values is not absent.
//
// No caller merges deliberately: every load site takes one complete theme, and
// equiv_check uses two separate registry objects rather than the singleton.
if (isStrict() && !t_problems) {
    // check first, on a registry of its own, so that a load that raises changes nothing
    auto problems = problemsIn(src);
    if (!problems.empty())
        throw ::Yeet::Core::Exception("ThemeRegistry (strict): " + problems[0]
            + (problems.size() > 1 ? " (and " + ::std::to_string(problems.size() - 1) + " more)" : ::std::string()));
}
_styles.clear();
_tokens.clear();
_fontPath.clear();
size_t i = 0;
auto skip = [&]() { while (i < src.size() && ::std::isspace((unsigned char)src[i])) ++i; };
auto parseStr = [&]() -> ::std::string {
    // `i` must never pass the end of the text. An unterminated
    // string used to leave it one past the end, and the next read then called substr
    // with a start beyond the string: std::out_of_range, a native exception, out of a
    // loader whose contract is that broken theme text does not throw.
    if (i < src.size()) ++i; // skip opening quote
    ::std::string s;
    while (i < src.size() && src[i] != '"') {
        if (src[i] == '\\' && i+1 < src.size()) { ++i; }
        s += src[i++];
    }
    if (i < src.size()) ++i; // skip closing quote
    return s;
};
auto readRaw = [&]() -> ::std::string {
    skip();
    if (i < src.size() && src[i] == '"') return '"' + parseStr() + '"';
    size_t start = i;
    while (i < src.size() && src[i] != ',' && src[i] != '}' && src[i] != '\n') ++i;
    return _trim(src.substr(start, i - start));
};

::std::string defaultFontRaw;
bool hasDefaultFont = false;

// Intermediate collection
::std::vector<::std::string> order;  // role order (first appearance)
::std::unordered_set<::std::string> seenRoles;
::std::unordered_map<::std::string, ::std::vector<::std::pair<::std::string,::std::string>>> rawRoles;
::std::unordered_map<::std::string, ::std::string> extendsOf;

skip(); if (i < src.size() && src[i] == '{') ++i; // outer {
while (i < src.size()) {
    skip();
    if (i >= src.size() || src[i] == '}') break;
    if (src[i] == ',') { ++i; continue; }
    if (src[i] != '"') { ++i; continue; }
    ::std::string topKey = parseStr();
    skip(); if (i < src.size() && src[i] == ':') ++i;
    skip();
    if (i < src.size() && src[i] != '{') {
        // A top-level entry whose value is not an object: not a role. It used to
        // be read as one — a note such as  "_comment": "…"  became a role, and its "props"
        // were the next role's opening brace and properties, so the role written AFTER the
        // note silently lost its style. The value is read and passed over. One such entry
        // means something:  "defaultFont": "/path/to/Font.ttf"  names the font every piece
        // of text uses unless its role has a fontPath of its own.
        ::std::string raw = readRaw();
        if (topKey == "defaultFont") { defaultFontRaw = raw; hasDefaultFont = true; }
        continue;
    }
    ++i; // inner {

    if (topKey == "$tokens") {
        // Collect token name -> raw value
        while (i < src.size()) {
            skip();
            if (i >= src.size() || src[i] == '}') { ++i; break; }
            if (src[i] == ',') { ++i; continue; }
            if (src[i] != '"') { ++i; continue; }
            ::std::string tk = parseStr();
            skip(); if (i < src.size() && src[i] == ':') ++i;
            _tokens[tk] = readRaw();
        }
        continue;
    }

    // A role object — collect its raw props (+ extends link)
    if (seenRoles.insert(topKey).second) order.push_back(topKey);   // (a linear search here made a theme of n roles cost n^2)
    auto& props = rawRoles[topKey];
    while (i < src.size()) {
        skip();
        if (i >= src.size() || src[i] == '}') { ++i; break; }
        if (src[i] == ',') { ++i; continue; }
        if (src[i] != '"') { ++i; continue; }
        ::std::string key = parseStr();
        skip(); if (i < src.size() && src[i] == ':') ++i;
        ::std::string raw = readRaw();
        if (key == "extends") {
            ::std::string p = raw;
            if (p.size() >= 2 && p.front() == '"' && p.back() == '"') p = p.substr(1, p.size() - 2);
            extendsOf[topKey] = p;
        } else {
            props.emplace_back(key, raw);
        }
    }
}

// Resolve a token reference: "$accent" -> the token's raw value; otherwise unchanged.
auto resolveTok = [&](const ::std::string& raw) -> ::std::string {
    ::std::string inner = raw;
    if (inner.size() >= 2 && inner.front() == '"' && inner.back() == '"') inner = inner.substr(1, inner.size() - 2);
    if (!inner.empty() && inner[0] == '$') {
        auto it = _tokens.find(inner.substr(1));
        if (it != _tokens.end()) return it->second;
        _problem("the token \"" + inner.substr(0, 60) + "\" is not defined");
    }
    return raw;
};

// Materialize each role: its `extends` chain applied parent-first, so a child overrides
// what it inherits.
//
// This used to be a recursive function, called afresh for every
// role: a chain of n roles each extending the one before recursed n deep (200,000 roles
// overflowed the stack — a theme file is data, and may come from anywhere) and re-applied
// the whole chain for every role (n^2: 3,000 chained roles took a second). Now a role
// whose ancestors form no cycle starts from its parent's finished style, and nothing
// recurses. A role whose chain runs into a cycle is malformed input; it is still
// materialised as before — its chain is walked until it would repeat — with the walk
// bounded.
auto parentOf = [&](const ::std::string& role) -> const ::std::string* {
    auto pe = extendsOf.find(role);
    return (pe != extendsOf.end() && rawRoles.count(pe->second)) ? &pe->second : nullptr;
};
// 1 = on the path being walked, 2 = its chain ends (no cycle), 3 = its chain reaches a cycle
::std::unordered_map<::std::string, int> chainKind;
for (auto& start : order) {
    ::std::vector<const ::std::string*> path;
    const ::std::string* cur = &start;
    int verdict = 2;
    while (cur) {
        auto k = chainKind.find(*cur);
        if (k != chainKind.end()) { verdict = (k->second == 1) ? 3 : k->second; break; }
        chainKind[*cur] = 1;
        path.push_back(cur);
        cur = parentOf(*cur);
    }
    for (auto* r : path) chainKind[*r] = verdict;
}
// The theme's default font ("defaultFont": a path, or a $token holding one). Like the roles
// it is REPLACED by a load: a theme that names none goes back to the built-in font. Only
// the active registry sets it — a theme opened for editing does not restyle the running app.
// (It is put in force at the end of the load, once the roles exist: a theme without the
// entry takes its `window` role's fontPath instead.)
::std::string themeDefaultFont = hasDefaultFont ? resolveTok(defaultFontRaw) : ::std::string();
if (themeDefaultFont.size() >= 2 && themeDefaultFont.front() == '"' && themeDefaultFont.back() == '"') themeDefaultFont = themeDefaultFont.substr(1, themeDefaultFont.size() - 2);
else if (hasDefaultFont) { _problem("\"defaultFont\" must be a string: the path of a font file"); themeDefaultFont.clear(); }

auto applyOwn = [&](const ::std::string& role, ComponentStyle& cs) {
    auto pr = rawRoles.find(role);
    if (pr != rawRoles.end()) {
        t_role = &role;
        for (auto& kv : pr->second) _applyProp(cs, kv.first, resolveTok(kv.second));
        t_role = nullptr;
    }
};
if (t_problems) {
    for (auto& role : order) {
        auto pe = extendsOf.find(role);
        if (pe != extendsOf.end() && !rawRoles.count(pe->second))
            _problem("role \"" + role + "\" extends \"" + pe->second.substr(0, 60) + "\", which is not defined");
        if (chainKind[role] == 3) _problem("role \"" + role + "\": its extends chain runs in a circle");
    }
}
for (auto& start : order) {
    if (_styles.count(start)) continue;
    if (chainKind[start] == 2) {
        // up to the nearest ancestor already finished, then down again
        ::std::vector<const ::std::string*> todo;
        const ::std::string* cur = &start;
        while (cur && !_styles.count(*cur)) { todo.push_back(cur); cur = parentOf(*cur); }
        for (auto it = todo.rbegin(); it != todo.rend(); ++it) {
            const ::std::string* parent = parentOf(**it);
            ComponentStyle cs = parent ? _styles[*parent] : ComponentStyle{};
            applyOwn(**it, cs);
            _styles[**it] = cs;
        }
    } else {
        ::std::vector<const ::std::string*> chain;
        ::std::unordered_set<::std::string> visiting;
        const ::std::string* cur = &start;
        while (cur && chain.size() < 1024 && visiting.insert(*cur).second) { chain.push_back(cur); cur = parentOf(*cur); }
        ComponentStyle cs;
        for (auto it = chain.rbegin(); it != chain.rend(); ++it) applyOwn(**it, cs);
        _styles[start] = cs;
    }
}
// The default font, now that the roles exist. The window role's fontPath is the theme's
// default font too, when the theme has no "defaultFont" entry of its own (see _fontPath).
// A NUL cannot be in a path.
{
    auto w = _styles.find("window");
    if (w != _styles.end() && w->second.isSet("fontPath") && w->second.fontPath.find('\0') == ::std::string::npos)
        _fontPath = w->second.fontPath;
    if (!hasDefaultFont) themeDefaultFont = _fontPath;
    if (!t_problems && this == &instance()) setDefaultFontPath(themeDefaultFont);
}
}

void ThemeRegistry::clearStyles() { instance()._styles.clear(); instance()._fontPath.clear(); setDefaultFontPath(::std::string()); }

void ThemeRegistry::loadFromFile(const ::std::string& path) {
// read a file, and only a file. Through an ifstream "to the
// end", a device has no end (/dev/zero was read until memory ran out), a directory
// raised a native std::ios_base::failure, and a NUL in the path named the file before
// it. Each is now what a missing file already was: a line on stderr, and nothing loaded.
auto skip = [&](const char* why) {
    if (isStrict())                                        // TH-6: say it, do not pass over it
        throw ::Yeet::Core::Exception(::std::string("ThemeRegistry loadFromFile (strict): ") + why + " " + path.c_str());
    ::std::cerr << "ThemeRegistry: " << why << " " << path.c_str() << ::std::endl;
};
if (path.find('\0') != ::std::string::npos) { skip("the path has a NUL byte in it:"); return; }
int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC | O_NONBLOCK);
if (fd < 0) { skip("cannot open"); return; }
struct stat st{};
if (::fstat(fd, &st) != 0 || !S_ISREG(st.st_mode)) { ::close(fd); skip("not a regular file:"); return; }
::std::string src;
try { src.resize(static_cast<size_t>(st.st_size)); }
catch (const ::std::bad_alloc&) { ::close(fd); skip("too large to load:"); return; }
size_t got = 0;
while (got < src.size()) {
    ssize_t r = ::read(fd, &src[got], src.size() - got);
    if (r < 0 && errno == EINTR) continue;
    if (r <= 0) break;
    got += static_cast<size_t>(r);
}
::close(fd);
src.resize(got);
loadFromString(src);
// A font named without a folder, or with a relative one, is beside the theme file — the
// window role's fontPath and the "defaultFont" entry alike.
auto slash = path.find_last_of('/');
if (slash != ::std::string::npos) {
    const ::std::string dir = path.substr(0, slash + 1);
    if (!_fontPath.empty() && _fontPath[0] != '/') _fontPath = dir + _fontPath;
    if (this == &instance()) {
        const ::std::string def = defaultFontPath();
        if (!def.empty() && def[0] != '/') setDefaultFontPath(dir + def);
    }
}
}

ComponentStyle ThemeRegistry::styleFor(const ::std::string& role) const {
auto it = _styles.find(role);
if (it != _styles.end()) return it->second;
return ComponentStyle{};  // defaults
}

// ── TEXT-1: font-weight → font-file resolution (pure, Blend2D-free) ───────────
bool fontWeightIsBold(int64_t weight) { return weight >= 600; }

// defaultFontCandidates / resolveFontPath are now header-only (inline) in
// yeet_graphics_theme.h so they compile into every translation unit and never
// depend on a separately-compiled theme.cpp object (avoids stale-object linker
// errors when only headers are refreshed). fontWeightIsBold stays here.

// ── Strict mode's checks (TH-6) ─────────────────────────────────────────────────
// The tolerant parser accepts anything, so the shape of the text is checked by a small
// reader of its own: a theme is an object whose values are objects whose values are
// strings, numbers, true or false — and nothing after it.
namespace {
struct StrictReader {
    const ::std::string& s; size_t i = 0; ::std::vector<::std::string>& out;
    bool failed = false;
    void fail(const ::std::string& what) {
        if (failed) return; failed = true;
        size_t line = 1; for (size_t k = 0; k < i && k < s.size(); ++k) if (s[k] == '\n') ++line;
        out.push_back("line " + ::std::to_string(line) + ": " + what);
    }
    void ws() { while (i < s.size() && ::std::isspace((unsigned char)s[i])) ++i; }
    bool str() {
        if (i >= s.size() || s[i] != '"') { fail("a string in double quotes was expected"); return false; }
        ++i;
        while (i < s.size() && s[i] != '"') {
            if ((unsigned char)s[i] < 0x20) { fail("a line break or control character inside a string"); return false; }
            if (s[i] == '\\') { ++i; if (i >= s.size()) break; }
            ++i;
        }
        if (i >= s.size()) { fail("a string is not closed"); return false; }
        ++i; return true;
    }
    bool scalar() {
        ws();
        if (i >= s.size()) { fail("the text ends where a value was expected"); return false; }
        if (s[i] == '"') return str();
        if (s[i] == '{' || s[i] == '[') { fail("a property's value must be a string, a number, true or false"); return false; }
        size_t start = i;
        while (i < s.size() && s[i] != ',' && s[i] != '}' && !::std::isspace((unsigned char)s[i])) ++i;
        ::std::string tok = s.substr(start, i - start);
        if (tok == "true" || tok == "false") return true;
        size_t k = 0; if (k < tok.size() && tok[k] == '-') ++k;
        size_t digits = 0; while (k < tok.size() && ::std::isdigit((unsigned char)tok[k])) { ++k; ++digits; }
        if (k < tok.size() && tok[k] == '.') { ++k; while (k < tok.size() && ::std::isdigit((unsigned char)tok[k])) { ++k; ++digits; } }
        if (digits == 0 || k != tok.size()) { i = start; fail("\"" + tok.substr(0, 40) + "\" is not a string, a number, true or false"); return false; }
        return true;
    }
    // { "key": <value>, ... } — `inner` says whether the values are objects or scalars
    bool object(bool inner) {
        ws();
        if (i >= s.size() || s[i] != '{') { fail(inner ? "a role must be an object: { ... }" : "a theme must be an object: { ... }"); return false; }
        ++i; ws();
        if (i < s.size() && s[i] == '}') { ++i; return true; }
        for (;;) {
            ws();
            const size_t name_at = i;
            if (!str()) return false;
            const bool default_font = !inner && s.compare(name_at, i - name_at, "\"defaultFont\"") == 0;
            ws(); if (i >= s.size() || s[i] != ':') { fail("a ':' was expected after a name"); return false; }
            ++i;
            if (!(inner || default_font ? scalar() : object(true))) return false;
            ws();
            if (i < s.size() && s[i] == ',') { ++i; continue; }
            if (i < s.size() && s[i] == '}') { ++i; return true; }
            fail(i >= s.size() ? "the text ends inside an object (a '}' is missing)" : "a ',' or '}' was expected");
            return false;
        }
    }
};
}  // namespace

::std::vector<::std::string> ThemeRegistry::problemsIn(const ::std::string& src) {
    ::std::vector<::std::string> problems;
    StrictReader r{src, 0, problems};
    if (r.object(false)) { r.ws(); if (r.i < src.size()) r.fail("there is text after the end of the theme"); }
    if (!problems.empty()) return problems;        // the shape is wrong: the rest would be noise
    ThemeRegistry scratch;
    t_problems = &problems; t_role = nullptr;
    try { scratch.loadFromString(src); } catch (...) { t_problems = nullptr; t_role = nullptr; throw; }
    t_problems = nullptr; t_role = nullptr;
    return problems;
}

}  // namespace Yeet::Graphics::Theme
