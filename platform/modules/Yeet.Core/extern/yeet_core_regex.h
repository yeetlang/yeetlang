// yeet_core_regex.h — Yeet Standard Library: Yeet.Core, the regex engine behind [String matches:]
// Part of the Yeet stdlib: module Yeet.Core, the prelude. Included by yeet_core.h.
// SPDX-License-Identifier: GPL-3.0-or-later WITH Yeet-Runtime-Library-Exception-1.0
// Part of the Yeet Runtime Library: GPLv3 with the Yeet Runtime Library Exception
// (LICENSE.RUNTIME-EXCEPTION at the repository root). A program built with Yeet may
// include this code and be distributed under terms of its author's choice.
//
// Project "Sieve" (audit finding B2, CWE-1333): a linear-time regular expression
// engine, owned by Yeet, header-only, with no dependency. It replaces libstdc++'s
// std::regex — a recursive backtracker that is exponential on nested quantifiers
// and overflows the native stack on long subjects — so that no pattern on any
// input can take more than O(|pattern| × |input|) time or O(|pattern|) memory.
//
// The construction is Thompson's NFA simulation (CACM 11(6), 1968) with Pike's
// per-thread capture registers (the sam editor, 1987), as described in Russ
// Cox's "Regular Expression Matching: the Virtual Machine Approach" (2009,
// swtch.com/~rsc/regexp). Every NFA thread runs in lock-step over the input,
// one byte at a time, at most one thread per program instruction per step;
// threads are kept in priority order, so the match found is the one a
// backtracker would find first (leftmost, then greedy-by-priority: the
// ECMAScript / Perl rule), including submatch boundaries. There is no
// backtracking and therefore no slow input. Nothing here is taken from RE2.
//
// Semantics: the ECMAScript (ECMA-262 §22.2) subset the docs already promise,
// over BYTES (Yeet Strings are UTF-8 bytes and String.length counts bytes, so
// Match.start/end stay byte offsets; `.` and `[^x]` match one byte of a
// multi-byte sequence, exactly as std::regex<char> did). Flags: `i` (ASCII
// case folding, applied at compile time) and `m` (^ and $ at line boundaries;
// the line terminators are \n and \r, as in ECMA-262).
//
// Refused at compile time, before any input is read, with a message that names
// the construct and says why: backreferences (\1…\9, \k<name>) and lookaround
// ((?=…), (?!…), (?<=…), (?<!…)). They are what make linear time impossible;
// Go's regexp and Rust's regex make the same refusal.
//
// Resource bounds, all at compile time, on the model of RE2 (max_mem), Go
// (expression size, repeat count ≤ 1000, nesting ≤ 1000) and Rust (size_limit,
// nest_limit): ONE search's time is O(|program| × |input|) and its memory
// O(|program| × slots), so bounding the program bounds both.
//
// Correction: that bound is per search, and [String matches:]
// returns EVERY match — one search per match. A pattern whose preferred branch has to
// read far ahead before a short match is settled on (`\d+x|\d` on a long run of digits,
// `.*b|a` on a run of a's) makes each of n matches cost O(n): O(|program| × |input|²)
// in all. Measured: 8,000 bytes 2.6 s, so 100 KB is minutes. Go's and Rust's all-matches
// iterators have the same worst case and document it. Left as it is by the owner's
// decision, as a work budget was for the single-search case.
//   YEET_CORE_REGEX_MAX_PROGRAM  instructions after counted repetition is
//                                expanded (a real pattern is a few hundred);
//   YEET_CORE_REGEX_MAX_REPEAT   the largest n or m in {n}, {n,}, {n,m} — a
//                                counted repetition IS n copies of its body;
//   YEET_CORE_REGEX_MAX_STATE    instructions × capture slots: the thread state
//                                the VM may hold at once (8 bytes an entry,
//                                two lists);
//   YEET_CORE_REGEX_MAX_DEPTH    nesting of groups (the parser and compiler
//                                recurse over nesting only; nothing recurses
//                                over the input).
// Each is a "matches: pattern too large …" refusal naming the size and the
// limit. Within them the worst case is a pattern that keeps every instruction
// live on every byte — about 70 ns × instructions × bytes, so a program at the
// cap on a 64 KiB subject is a few seconds; the owner chose this bound, as RE2,
// Go and Rust do, over a counted work budget (PCRE2's match_limit) or a
// wall-clock timeout (.NET, Ruby 3.2).
//
// Four places this engine is deliberately stricter or more exact than libstdc++
// (all follow ECMA-262; nothing in the tree used any of them):
//   - a quantifier on a quantifier (`a**`, `a{2}{3}`, the possessive-looking
//     `a++`) is "nothing to repeat", as in JavaScript; libstdc++ silently nests;
//   - an optional iteration of a quantified sub-pattern that matches the empty
//     string fails (ECMA-262 RepeatMatcher: "if min = 0 and y's endIndex =
//     x's endIndex, return failure"), so `(a?){1,2}` on "a" captures "a" and
//     `(|a)*` on "aa" matches "aa"; libstdc++ allows one extra empty iteration
//     and reports "" / an empty match. The Mark/Check instructions implement
//     the rule; the differential test suite pins these cases against the spec;
//   - after an empty match, the retry at the same position still sees the byte
//     before it, so `^`, `\b` and `\B` there mean what they mean elsewhere;
//     std::sregex_iterator's retry omits match_prev_avail and treats that
//     position as the beginning of the input;
//   - `[[:alpha:]]` is a class of `[ : a l p h` followed by a literal `]`, as
//     in JavaScript; libstdc++ accepted POSIX classes as an extension.
// Captures inside a repeated group keep the last iteration that set them
// (`(?:(a)|b)*` on "ab" gives g1 = "a"), as libstdc++, Perl, PCRE, Go and Rust
// all do; ECMA-262 alone resets them each iteration.
//
// Layout: parser (pattern → AST) → compiler (AST → program) → VM (program ×
// input → captures) → the all-matches loop with std::regex_iterator's exact
// stepping rule. The /pattern/flags splitter lives here too.

#pragma once

#include <bitset>
#include <cstdint>
#include <cstring>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

// The largest compiled program, in instructions, after counted repetition is
// expanded. 10 000 keeps the worst case (every instruction live on every byte)
// to ~0.7 ms per KiB of input; a real pattern is a few hundred instructions,
// the tree's largest ~60. Override at compile time for vetted inputs.
#ifndef YEET_CORE_REGEX_MAX_PROGRAM
#define YEET_CORE_REGEX_MAX_PROGRAM 10000u
#endif
// The largest count in {n}, {n,} or {n,m}: a counted repetition is expanded
// into that many copies of its body (Go's limit is the same 1000).
#ifndef YEET_CORE_REGEX_MAX_REPEAT
#define YEET_CORE_REGEX_MAX_REPEAT 1000u
#endif
// The most thread state the VM may hold: instructions × slots, where slots is
// 2 × (capture groups + 1) plus one register per guarded loop. Each entry is
// 8 bytes and there are two lists, so 4 000 000 entries is 64 MB at the very
// worst (a pattern whose every instruction is a live thread with every slot).
#ifndef YEET_CORE_REGEX_MAX_STATE
#define YEET_CORE_REGEX_MAX_STATE 4000000u
#endif
// The deepest nesting of groups the parser accepts: the parser and compiler
// recurse over nesting (never over the input), so this bounds their stack.
#ifndef YEET_CORE_REGEX_MAX_DEPTH
#define YEET_CORE_REGEX_MAX_DEPTH 1000u
#endif

// The VM's thread lists and closure stack start at this many entries and double on demand.
// It is a starting size, not a limit; the tests build with 1 so that every growth path runs.
#ifndef YEET_CORE_REGEX_VM_INITIAL
#define YEET_CORE_REGEX_VM_INITIAL 32u
#endif

namespace Yeet::Core::regex {

// ── Errors ────────────────────────────────────────────────────────────────────

// Every failure to compile a pattern. what() is the complete Yeet-facing text:
// "Regex error: …" for a malformed pattern (the prefix callers already test
// for), "matches: …" for a construct this engine refuses or a program over the
// size limit. yeet_string_matches rethrows it as a Yeet Exception unchanged.
struct Error : public ::std::runtime_error {
    enum Kind { Syntax, Unsupported, TooLarge };
    Kind kind;
    Error(Kind k, const ::std::string& msg) : ::std::runtime_error(msg), kind(k) {}
};

// ── Flags and the /pattern/flags form ────────────────────────────────────────

struct Flags {
    bool icase = false;      // i — ASCII case-insensitive
    bool multiline = false;  // m — ^ and $ also match at \n and \r
};

struct Delimited {
    ::std::string pattern;
    Flags flags;
};

// the delimited form is recognised only when it is unambiguously one
// — a leading '/', a later closing '/', and NOTHING but flag letters (i, m)
// after it. A pattern that doesn't fit that shape (one that merely contains
// slashes, "/a/b"; one with an unknown flag letter; a lone leading '/') is
// used verbatim with no flags.
inline Delimited split_delimited(const ::std::string& pattern_str) {
    Delimited d;
    d.pattern = pattern_str;
    if (pattern_str.size() >= 2 && pattern_str.front() == '/') {
        auto last_slash = pattern_str.rfind('/');
        if (last_slash > 0) {
            ::std::string flag_str = pattern_str.substr(last_slash + 1);
            bool all_flags = true;
            for (char f : flag_str) {
                if (f != 'i' && f != 'm') {
                    all_flags = false;
                    break;
                }
            }
            if (all_flags) {
                d.pattern = pattern_str.substr(1, last_slash - 1);
                for (char f : flag_str) {
                    if (f == 'i') {
                        d.flags.icase = true;
                    }
                    if (f == 'm') {
                        d.flags.multiline = true;
                    }
                }
            }
        }
    }
    return d;
}

// ── Character sets ────────────────────────────────────────────────────────────

using ByteSet = ::std::bitset<256>;

inline bool yeet_regex_is_word(unsigned char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_';
}
inline bool yeet_regex_is_line_terminator(unsigned char c) { return c == '\n' || c == '\r'; }

inline ByteSet yeet_regex_set_digit() { ByteSet s;
    for (int c = '0'; c <= '9'; c++) {
        s.set((size_t)c);
    }
    return s;
}
inline ByteSet yeet_regex_set_word()  { ByteSet s;
    for (int c = 0; c < 256; c++) {
        if (yeet_regex_is_word((unsigned char)c)) {
            s.set((size_t)c);
        }
    }
    return s;
}
inline ByteSet yeet_regex_set_space() {
    // ECMA-262 WhiteSpace ∪ LineTerminator, restricted to single bytes: \t \n \v \f \r and space.
    ByteSet s; s.set('\t'); s.set('\n'); s.set('\v'); s.set('\f'); s.set('\r'); s.set(' '); return s;
}
// `.`: any byte except a line terminator (ECMA-262; there is no `s` flag).
inline ByteSet yeet_regex_set_any() { ByteSet s; s.set(); s.reset('\n'); s.reset('\r'); return s; }

// ASCII case folding for the `i` flag: every letter in the set brings its other case.
inline void yeet_regex_fold_set(ByteSet& s) {
    for (int c = 'a'; c <= 'z'; c++) {
        int u = c - ('a' - 'A');
        if (s.test((size_t)c) || s.test((size_t)u)) { s.set((size_t)c); s.set((size_t)u); }
    }
}

// ── AST ───────────────────────────────────────────────────────────────────────

struct Node;
using NodePtr = ::std::unique_ptr<Node>;

struct Node {
    enum Kind { Empty, Literal, Any, Class, Concat, Alt, Group, Repeat, Bol, Eol, WordB, NotWordB };
    Kind kind;
    unsigned char byte = 0;            // Literal
    ByteSet set;                       // Class (positive set, before negation)
    bool negate = false;               // Class
    ::std::vector<NodePtr> children;   // Concat, Alt
    NodePtr child;                     // Group, Repeat
    int capture = -1;                  // Group: capture index (1-based), -1 for (?:…)
    uint64_t min = 0, max = 0;         // Repeat; max == kInfinity for no upper bound
    bool greedy = true;                // Repeat
    int guard = -1;                    // Repeat: Mark/Check register, -1 when the body can't match empty
    static constexpr uint64_t kInfinity = ~uint64_t(0);
    explicit Node(Kind k) : kind(k) {}
};

// ── Parser ────────────────────────────────────────────────────────────────────

class Parser {
public:
    Parser(const ::std::string& pattern, Flags flags) : _p(pattern), _flags(flags) {}

    // pattern → AST. Throws Error.
    NodePtr parse(int& group_count) {
        _pos = 0; _groups = 0; _depth = 0;
        NodePtr n = parse_alternation();
        if (_pos < _p.size()) {
            // Only a ')' can stop parse_alternation before the end.
            syntax("unmatched ')' at offset " + ::std::to_string(_pos));
        }
        group_count = _groups;
        return n;
    }

private:
    const ::std::string& _p;
    Flags _flags;
    size_t _pos = 0;
    int _groups = 0;
    unsigned _depth = 0;

    [[noreturn]] void syntax(const ::std::string& what) { throw Error(Error::Syntax, "Regex error: " + what); }
    [[noreturn]] void refuse(const ::std::string& what) { throw Error(Error::Unsupported, "matches: " + what); }

    bool at_end() const { return _pos >= _p.size(); }
    unsigned char peek(size_t ahead = 0) const { return _pos + ahead < _p.size() ? (unsigned char)_p[_pos + ahead] : 0; }
    bool has(size_t ahead) const { return _pos + ahead < _p.size(); }

    static bool is_digit(unsigned char c) { return c >= '0' && c <= '9'; }
    static int hex_value(unsigned char c) {
        if (c >= '0' && c <= '9') {
            return c - '0';
        }
        if (c >= 'a' && c <= 'f') {
            return c - 'a' + 10;
        }
        if (c >= 'A' && c <= 'F') {
            return c - 'A' + 10;
        }
        return -1;
    }

    static NodePtr make_literal(unsigned char b) { NodePtr n(new Node(Node::Literal)); n->byte = b; return n; }
    static NodePtr make_class(const ByteSet& s, bool negate) { NodePtr n(new Node(Node::Class)); n->set = s; n->negate = negate; return n; }

    NodePtr parse_alternation() {
        ::std::vector<NodePtr> alts;
        alts.push_back(parse_concat());
        while (!at_end() && peek() == '|') {
            _pos++;
            alts.push_back(parse_concat());
        }
        if (alts.size() == 1) {
            return ::std::move(alts[0]);
        }
        NodePtr n(new Node(Node::Alt));
        n->children = ::std::move(alts);
        return n;
    }

    NodePtr parse_concat() {
        ::std::vector<NodePtr> items;
        while (!at_end() && peek() != '|' && peek() != ')') {
            items.push_back(parse_repeat());
        }
        if (items.empty()) {
            return NodePtr(new Node(Node::Empty));
        }
        if (items.size() == 1) {
            return ::std::move(items[0]);
        }
        NodePtr n(new Node(Node::Concat));
        n->children = ::std::move(items);
        return n;
    }

    static bool is_quantifier_start(unsigned char c) { return c == '*' || c == '+' || c == '?' || c == '{'; }

    NodePtr parse_repeat() {
        size_t atom_at = _pos;
        NodePtr atom = parse_atom();
        if (at_end() || !is_quantifier_start(peek())) {
            return atom;
        }
        if (atom->kind == Node::Bol || atom->kind == Node::Eol || atom->kind == Node::WordB || atom->kind == Node::NotWordB) {
            syntax("nothing to repeat: a quantifier cannot follow an assertion (offset " + ::std::to_string(_pos) + ")");
        }
        uint64_t mn = 0, mx = 0;
        unsigned char q = peek();
        if (q == '*')      { _pos++; mn = 0; mx = Node::kInfinity; }
        else if (q == '+') { _pos++; mn = 1; mx = Node::kInfinity; }
        else if (q == '?') { _pos++; mn = 0; mx = 1; }
        else {
            // {n} {n,} {n,m} — ECMA-262 proper; a '{' that isn't one is an error
            // (as libstdc++ reports), not a literal.
            size_t brace_at = _pos;
            _pos++;
            if (!parse_count(mn)) {
                syntax("invalid quantifier at offset " + ::std::to_string(brace_at) + ": expected {n}, {n,} or {n,m}");
            }
            if (at_end()) {
                syntax("unterminated quantifier '{' at offset " + ::std::to_string(brace_at));
            }
            if (peek() == '}') { _pos++; mx = mn; }
            else if (peek() == ',') {
                _pos++;
                if (!at_end() && peek() == '}') { _pos++; mx = Node::kInfinity; }
                else {
                    if (!parse_count(mx)) {
                        syntax("invalid quantifier at offset " + ::std::to_string(brace_at) + ": expected {n}, {n,} or {n,m}");
                    }
                    if (at_end() || peek() != '}') {
                        syntax("unterminated quantifier '{' at offset " + ::std::to_string(brace_at));
                    }
                    _pos++;
                    if (mx < mn) {
                        syntax("invalid quantifier range {" + ::std::to_string(mn) + "," + ::std::to_string(mx) + "}: the minimum exceeds the maximum");
                    }
                }
            } else {
                syntax("invalid quantifier at offset " + ::std::to_string(brace_at) + ": expected {n}, {n,} or {n,m}");
            }
        }
        if (mn > YEET_CORE_REGEX_MAX_REPEAT || (mx != Node::kInfinity && mx > YEET_CORE_REGEX_MAX_REPEAT)) {
            throw Error(Error::TooLarge, "matches: repeat count too large (" + _p.substr(atom_at, _pos - atom_at) + "): the limit is "
                        + ::std::to_string((unsigned)YEET_CORE_REGEX_MAX_REPEAT) + " — a counted repetition is expanded into that many copies of its body");
        }
        bool greedy = true;
        if (!at_end() && peek() == '?') { _pos++; greedy = false; }
        if (!at_end() && is_quantifier_start(peek())) {
            syntax("nothing to repeat: a quantifier follows a quantifier at offset " + ::std::to_string(_pos)
                   + " (group the repeated part: (?:" + _p.substr(atom_at, _pos - atom_at) + "))");
        }
        NodePtr n(new Node(Node::Repeat));
        n->child = ::std::move(atom);
        n->min = mn; n->max = mx; n->greedy = greedy;
        return n;
    }

    // Digits → count. A count past the program limit is reported as too large
    // later by the compiler's size pass (saturating), so cap it here.
    bool parse_count(uint64_t& out) {
        if (at_end() || !is_digit(peek())) {
            return false;
        }
        uint64_t v = 0;
        while (!at_end() && is_digit(peek())) {
            unsigned d = peek() - '0';
            if (v > (uint64_t(1) << 40)) { v = uint64_t(1) << 40;
            } // saturate; far past any limit
            else {
                v = v * 10 + d;
            }
            _pos++;
        }
        out = v;
        return true;
    }

    NodePtr parse_atom() {
        unsigned char c = peek();
        switch (c) {
        case '(': return parse_group();
        case ')': syntax("unmatched ')' at offset " + ::std::to_string(_pos));
        case '[': return parse_class();
        case '.': { _pos++; return NodePtr(new Node(Node::Any)); }
        case '^': { _pos++; return NodePtr(new Node(Node::Bol)); }
        case '$': { _pos++; return NodePtr(new Node(Node::Eol)); }
        case '\\': return parse_escape();
        case '*': case '+': case '?':
            syntax(::std::string("nothing to repeat: '") + (char)c + "' at offset " + ::std::to_string(_pos) + " has nothing before it");
        case '{':
            syntax("invalid quantifier at offset " + ::std::to_string(_pos) + ": '{' must form {n}, {n,} or {n,m} (write \\{ for a literal brace)");
        default:
            _pos++;
            return make_literal(c);
        }
    }

    NodePtr parse_group() {
        size_t open_at = _pos;
        _pos++;  // '('
        int capture = -1;
        if (!at_end() && peek() == '?') {
            unsigned char k = peek(1);
            if (k == ':') { _pos += 2; }
            else if (k == '=' || k == '!') {
                refuse(::std::string("lookaround ((?") + (char)k + "…)) is not supported: this engine guarantees linear time. "
                       "Test the two conditions with two matches: calls.");
            }
            else if (k == '<' && (peek(2) == '=' || peek(2) == '!')) {
                refuse(::std::string("lookaround ((?<") + (char)peek(2) + "…)) is not supported: this engine guarantees linear time. "
                       "Test the two conditions with two matches: calls.");
            }
            else if (k == '<' || k == 'P') {
                syntax("named groups ((?<name>…)) are not supported at offset " + ::std::to_string(open_at) + "; use a numbered group");
            }
            else if (k == '>' || k == '(' || k == 'R' || k == '|' || k == '#') {
                syntax(::std::string("unknown group syntax '(?") + (char)k + "' at offset " + ::std::to_string(open_at)
                       + " (atomic groups, conditionals, recursion and comments are not ECMAScript)");
            }
            else {
                syntax(::std::string("unknown group syntax '(?") + (k ? ::std::string(1, (char)k) : ::std::string()) + "' at offset " + ::std::to_string(open_at));
            }
        } else {
            capture = ++_groups;
        }
        if (++_depth > YEET_CORE_REGEX_MAX_DEPTH) {
            syntax("pattern nests groups deeper than " + ::std::to_string((unsigned)YEET_CORE_REGEX_MAX_DEPTH) + " levels");
        }
        NodePtr inner = parse_alternation();
        _depth--;
        if (at_end() || peek() != ')') {
            syntax("unmatched '(' at offset " + ::std::to_string(open_at));
        }
        _pos++;  // ')'
        NodePtr n(new Node(Node::Group));
        n->child = ::std::move(inner);
        n->capture = capture;
        return n;
    }

    // An escape outside a class. On entry _pos is at the backslash.
    NodePtr parse_escape() {
        size_t at = _pos;
        _pos++;
        if (at_end()) {
            syntax("pattern ends with a backslash");
        }
        unsigned char c = peek();
        _pos++;
        switch (c) {
        case 'd': return make_class(yeet_regex_set_digit(), false);
        case 'D': return make_class(yeet_regex_set_digit(), true);
        case 'w': return make_class(yeet_regex_set_word(), false);
        case 'W': return make_class(yeet_regex_set_word(), true);
        case 's': return make_class(yeet_regex_set_space(), false);
        case 'S': return make_class(yeet_regex_set_space(), true);
        case 'b': return NodePtr(new Node(Node::WordB));
        case 'B': return NodePtr(new Node(Node::NotWordB));
        case 'k': {
            // \k<name>: a named backreference.
            size_t end = _p.find('>', _pos);
            ::std::string shown = end == ::std::string::npos ? "\\k" : _p.substr(at, end + 1 - at);
            refuse("backreferences (" + shown + ") are not supported: this engine guarantees linear time, and a backreference "
                   "makes matching NP-hard. Match the group, then compare the captures in Yeet.");
        }
        case 'u': {
            // \uHHHH: a code point. Below U+0080 it is one byte; above, the engine
            // matches bytes, so it becomes the literal UTF-8 sequence.
            uint32_t cp = 0;
            if (!parse_hex(4, cp)) {
                syntax("invalid escape '\\u' at offset " + ::std::to_string(at) + ": expected four hex digits");
            }
            return utf8_sequence(cp);
        }
        default: {
            unsigned char b;
            if (simple_escape(c, at, b)) {
                return make_literal(b);
            }
            if (c >= '1' && c <= '9') {
                size_t end = _pos;
                while (end < _p.size() && is_digit((unsigned char)_p[end])) {
                    end++;
                }
                refuse("backreferences (" + _p.substr(at, end - at) + ") are not supported: this engine guarantees linear time, and a backreference "
                       "makes matching NP-hard. Match the group, then compare the captures in Yeet.");
            }
            // Identity escape (ECMA-262 Annex B): the character itself.
            return make_literal(c);
        }
        }
    }

    // The escapes that stand for one byte, shared by the two escape contexts.
    // On entry the escape letter `c` has been consumed; `at` is the backslash.
    bool simple_escape(unsigned char c, size_t at, unsigned char& out) {
        switch (c) {
        case 'n': out = '\n'; return true;
        case 't': out = '\t'; return true;
        case 'r': out = '\r'; return true;
        case 'f': out = '\f'; return true;
        case 'v': out = '\v'; return true;
        case '0':
            if (!at_end() && is_digit(peek())) {
                syntax("invalid escape at offset " + ::std::to_string(at) + ": legacy octal escapes are not supported (write \\x00…\\xFF)");
            }
            out = 0; return true;
        case 'x': {
            uint32_t v = 0;
            if (!parse_hex(2, v)) {
                syntax("invalid escape '\\x' at offset " + ::std::to_string(at) + ": expected two hex digits");
            }
            out = (unsigned char)v; return true;
        }
        case 'c': {
            if (at_end()) {
                syntax("invalid escape '\\c' at offset " + ::std::to_string(at) + ": expected a letter");
            }
            unsigned char l = peek();
            if (!((l >= 'a' && l <= 'z') || (l >= 'A' && l <= 'Z'))) {
                syntax("invalid escape '\\c' at offset " + ::std::to_string(at) + ": expected a letter");
            }
            _pos++;
            out = (unsigned char)(l % 32); return true;
        }
        default: return false;
        }
    }

    bool parse_hex(int digits, uint32_t& out) {
        uint32_t v = 0;
        for (int i = 0; i < digits; i++) {
            if (at_end()) {
                return false;
            }
            int h = hex_value(peek());
            if (h < 0) {
                return false;
            }
            v = v * 16 + (uint32_t)h;
            _pos++;
        }
        out = v;
        return true;
    }

    NodePtr utf8_sequence(uint32_t cp) {
        if (cp < 0x80) {
            return make_literal((unsigned char)cp);
        }
        ::std::string bytes;
        if (cp < 0x800) { bytes += (char)(0xC0 | (cp >> 6)); bytes += (char)(0x80 | (cp & 0x3F)); }
        else { bytes += (char)(0xE0 | (cp >> 12)); bytes += (char)(0x80 | ((cp >> 6) & 0x3F)); bytes += (char)(0x80 | (cp & 0x3F)); }
        NodePtr n(new Node(Node::Concat));
        for (unsigned char b : bytes) {
            n->children.push_back(make_literal(b));
        }
        return n;
    }

    // [...]: on entry _pos is at '['.
    NodePtr parse_class() {
        size_t open_at = _pos;
        _pos++;
        bool negate = false;
        if (!at_end() && peek() == '^') { negate = true; _pos++; }
        ByteSet set;
        // An item is either one byte (which may start a range) or a class escape.
        bool have_prev = false;          // the previous item was a single byte, usable as a range start
        unsigned char prev = 0;
        while (true) {
            if (at_end()) {
                syntax("unterminated character class '[' at offset " + ::std::to_string(open_at));
            }
            unsigned char c = peek();
            if (c == ']') { _pos++; break; }
            // A range: prev '-' next, where next isn't ']'.
            if (c == '-' && have_prev && has(1) && peek(1) != ']') {
                size_t dash_at = _pos;
                _pos++;
                bool is_set = false; ByteSet hi_set; unsigned char hi = 0;
                class_item(hi, hi_set, is_set, open_at);
                if (is_set) {
                    syntax("invalid range in character class at offset " + ::std::to_string(dash_at) + ": a class escape (\\d, \\w, \\s) cannot end a range");
                }
                if (hi < prev) {
                    syntax("invalid range in character class at offset " + ::std::to_string(dash_at) + ": the range is out of order");
                }
                for (unsigned v = prev; v <= hi; v++) {
                    set.set(v);
                }
                have_prev = false;
                continue;
            }
            bool is_set = false; ByteSet item_set; unsigned char b = 0;
            class_item(b, item_set, is_set, open_at);
            if (is_set) {
                set |= item_set;
                have_prev = false;
                // ECMA-262 (and libstdc++): a class escape cannot start a range.
                if (!at_end() && peek() == '-' && has(1) && peek(1) != ']') {
                    syntax("invalid range in character class at offset " + ::std::to_string(_pos) + ": a class escape (\\d, \\w, \\s) cannot start a range");
                }
            } else {
                set.set(b);
                have_prev = true;
                prev = b;
            }
        }
        return make_class(set, negate);
    }

    // One class item at _pos: a literal byte, an escaped byte, or a class escape (a set).
    void class_item(unsigned char& byte, ByteSet& set, bool& is_set, size_t open_at) {
        unsigned char c = peek();
        if (c != '\\') { _pos++; byte = c; is_set = false; return; }
        size_t at = _pos;
        _pos++;
        if (at_end()) {
            syntax("unterminated character class '[' at offset " + ::std::to_string(open_at));
        }
        unsigned char e = peek();
        _pos++;
        is_set = true;
        switch (e) {
        case 'd': set = yeet_regex_set_digit(); return;
        case 'D': set = yeet_regex_set_digit(); set.flip(); return;
        case 'w': set = yeet_regex_set_word(); return;
        case 'W': set = yeet_regex_set_word(); set.flip(); return;
        case 's': set = yeet_regex_set_space(); return;
        case 'S': set = yeet_regex_set_space(); set.flip(); return;
        default: break;
        }
        is_set = false;
        if (e == 'b') { byte = '\b'; return; }   // backspace inside a class (ECMA-262)
        if (e == 'u') {
            uint32_t cp = 0;
            if (!parse_hex(4, cp)) {
                syntax("invalid escape '\\u' at offset " + ::std::to_string(at) + ": expected four hex digits");
            }
            if (cp >= 0x80) {
                syntax("invalid escape at offset " + ::std::to_string(at) + ": \\u above \\u007F inside a character class is not one byte (the engine matches bytes; list the UTF-8 bytes with \\xHH or match the character outside the class)");
            }
            byte = (unsigned char)cp; return;
        }
        unsigned char b;
        if (simple_escape(e, at, b)) { byte = b; return; }
        if (e >= '1' && e <= '9') {
            syntax("invalid escape '\\" + ::std::string(1, (char)e) + "' at offset " + ::std::to_string(at) + " inside a character class");
        }
        if (e == 'k') {
            syntax("invalid escape '\\k' at offset " + ::std::to_string(at) + " inside a character class");
        }
        byte = e;  // identity escape: \] \- \\ \^ and any other
    }
};

// ── Program ───────────────────────────────────────────────────────────────────

enum class Op : uint8_t {
    Byte,      // x: the byte
    Any,       // any byte but \n \r
    Class,     // x: index into Program::classes
    Split,     // x preferred, y second
    Jmp,       // x
    Save,      // x: slot ← position
    Mark,      // x: guard register ← position (start of an optional iteration)
    Check,     // x: fail this thread if guard register == position (the iteration matched empty)
    Bol, Eol,  // ^ $ (multiline per Program::flags)
    WordB, NotWordB,
    Match
};

struct Inst {
    Op op;
    uint32_t x = 0;
    uint32_t y = 0;
};

struct Program {
    ::std::vector<Inst> insts;
    ::std::vector<ByteSet> classes;
    uint32_t ngroups = 0;   // capture groups, group 0 excluded
    uint32_t nslots = 0;    // 2 × (ngroups + 1) capture slots + guard registers
    Flags flags;
    // The first-byte filter: when has_first, no match is
    // empty and every match begins with a byte in `first`, so a search with
    // no thread alive may jump straight to the next such byte. first_single is that byte
    // when there is exactly one (the jump is then memchr), else -1.
    bool has_first = false;
    int first_single = -1;
    ByteSet first;
};

// ── Compiler ──────────────────────────────────────────────────────────────────

class Compiler {
public:
    explicit Compiler(Flags flags) : _flags(flags) {}

    Program compile(Node& root, int ngroups) {
        _prog.flags = _flags;
        _prog.ngroups = (uint32_t)ngroups;
        _guards = 0;
        assign_guards(root);
        _prog.nslots = 2u * (uint32_t)(ngroups + 1) + (uint32_t)_guards;
        // Size first, so a too-large program is refused with its size before
        // any of it is built.
        uint64_t total = sat_add(size_of(root), 3);  // Save 0, Save 1, Match
        if (total > YEET_CORE_REGEX_MAX_PROGRAM) {
            ::std::string n = total >= kSat ? "over 10^18" : ::std::to_string(total);
            throw Error(Error::TooLarge, "matches: pattern too large after expansion (" + n + " instructions > "
                        + ::std::to_string((unsigned)YEET_CORE_REGEX_MAX_PROGRAM) + ")");
        }
        uint64_t state = sat_mul(total, _prog.nslots);
        if (state > YEET_CORE_REGEX_MAX_STATE) {
            throw Error(Error::TooLarge, "matches: pattern too large: " + ::std::to_string(total) + " instructions × "
                        + ::std::to_string(_prog.nslots) + " capture slots = " + ::std::to_string(state) + " thread-state entries > "
                        + ::std::to_string((unsigned)YEET_CORE_REGEX_MAX_STATE) + " (fewer capture groups, or (?:…) for groups you don't read)");
        }
        _prog.insts.reserve((size_t)total);
        emit(Op::Save, 0);
        emit_node(root);
        emit(Op::Save, 1);
        emit(Op::Match);
        return ::std::move(_prog);
    }

private:
    Flags _flags;
    Program _prog;
    int _guards = 0;
    static constexpr uint64_t kSat = uint64_t(1) << 62;

    static uint64_t sat_add(uint64_t a, uint64_t b) { uint64_t r = a + b; return (r < a || r >= kSat) ? kSat : r; }
    static uint64_t sat_mul(uint64_t a, uint64_t b) {
        if (a == 0 || b == 0) {
            return 0;
        }
        if (a >= kSat || b >= kSat || a > kSat / b) {
            return kSat;
        }
        return a * b;
    }

    static bool nullable(const Node& n) {
        switch (n.kind) {
        case Node::Empty: case Node::Bol: case Node::Eol: case Node::WordB: case Node::NotWordB: return true;
        case Node::Literal: case Node::Any: case Node::Class: return false;
        case Node::Concat:
            for (auto& c : n.children) {
                if (!nullable(*c)) {
                    return false;
                }
            }
            return true;
        case Node::Alt:
            for (auto& c : n.children) {
                if (nullable(*c)) {
                    return true;
                }
            }
            return false;
        case Node::Group:  return nullable(*n.child);
        case Node::Repeat: return n.min == 0 || nullable(*n.child);
        }
        return false;
    }

    // A Repeat whose optional iterations could match empty gets a guard
    // register (ECMA-262 RepeatMatcher's empty-iteration rule).
    void assign_guards(Node& n) {
        switch (n.kind) {
        case Node::Concat: case Node::Alt:
            for (auto& c : n.children) {
                assign_guards(*c);
            }
            break;
        case Node::Group: assign_guards(*n.child); break;
        case Node::Repeat:
            assign_guards(*n.child);
            if (n.max > n.min && nullable(*n.child)) {
                n.guard = _guards++;
            }
            break;
        default: break;
        }
    }

    // Exactly the instruction count emit_node produces.
    uint64_t size_of(const Node& n) const {
        switch (n.kind) {
        case Node::Empty: return 0;
        case Node::Literal: case Node::Any: case Node::Class:
        case Node::Bol: case Node::Eol: case Node::WordB: case Node::NotWordB: return 1;
        case Node::Concat: { uint64_t s = 0;
            for (auto& c : n.children) {
                s = sat_add(s, size_of(*c));
            }
            return s;
        }
        case Node::Alt: {
            uint64_t s = 0;
            for (auto& c : n.children) {
                s = sat_add(s, size_of(*c));
            }
            uint64_t k = n.children.size();
            return sat_add(s, sat_mul(k - 1, 2));  // a Split and a Jmp per alternative but the last
        }
        case Node::Group: return sat_add(size_of(*n.child), n.capture >= 0 ? 2 : 0);
        case Node::Repeat: {
            uint64_t body = size_of(*n.child);
            uint64_t g = n.guard >= 0 ? 2 : 0;
            uint64_t s = sat_mul(n.min, body);
            if (n.max == Node::kInfinity) {
                s = sat_add(s, sat_add(body, sat_add(2, g))); // Split, body, Jmp (+ Mark/Check)
            } else {
                s = sat_add(s, sat_mul(n.max - n.min, sat_add(body, sat_add(1, g)))); // Split, body (+ Mark/Check) per optional copy
            }
            return s;
        }
        }
        return 0;
    }

    uint32_t pc() const { return (uint32_t)_prog.insts.size(); }
    uint32_t emit(Op op, uint32_t x = 0, uint32_t y = 0) {
        _prog.insts.push_back(Inst{op, x, y});
        return pc() - 1;
    }

    uint32_t class_index(const ByteSet& s) {
        // Small programs: linear search for an identical set keeps the table tiny.
        for (size_t i = 0; i < _prog.classes.size(); i++) {
            if (_prog.classes[i] == s) {
                return (uint32_t)i;
            }
        }
        _prog.classes.push_back(s);
        return (uint32_t)_prog.classes.size() - 1;
    }

    void emit_node(const Node& n) {
        switch (n.kind) {
        case Node::Empty: break;
        case Node::Literal: {
            unsigned char b = n.byte;
            bool alpha = (b >= 'a' && b <= 'z') || (b >= 'A' && b <= 'Z');
            if (_flags.icase && alpha) {
                ByteSet s; s.set(b); yeet_regex_fold_set(s);
                emit(Op::Class, class_index(s));
            } else {
                emit(Op::Byte, b);
            }
            break;
        }
        case Node::Any: emit(Op::Any); break;
        case Node::Class: {
            ByteSet s = n.set;
            if (_flags.icase) {
                yeet_regex_fold_set(s); // widen, then negate: [^a] with i excludes A too
            }
            if (n.negate) {
                s.flip();
            }
            emit(Op::Class, class_index(s));
            break;
        }
        case Node::Bol: emit(Op::Bol); break;
        case Node::Eol: emit(Op::Eol); break;
        case Node::WordB: emit(Op::WordB); break;
        case Node::NotWordB: emit(Op::NotWordB); break;
        case Node::Concat:
            for (auto& c : n.children) {
                emit_node(*c);
            }
            break;
        case Node::Alt: {
            // Split L1, L2; L1: a; Jmp End; L2: Split … ; last alternative falls through.
            ::std::vector<uint32_t> jmps;
            for (size_t i = 0; i < n.children.size(); i++) {
                if (i + 1 < n.children.size()) {
                    uint32_t split = emit(Op::Split);
                    _prog.insts[split].x = pc();
                    emit_node(*n.children[i]);
                    jmps.push_back(emit(Op::Jmp));
                    _prog.insts[split].y = pc();
                } else {
                    emit_node(*n.children[i]);
                }
            }
            for (uint32_t j : jmps) {
                _prog.insts[j].x = pc();
            }
            break;
        }
        case Node::Group:
            if (n.capture >= 0) {
                emit(Op::Save, 2u * (uint32_t)n.capture);
            }
            emit_node(*n.child);
            if (n.capture >= 0) {
                emit(Op::Save, 2u * (uint32_t)n.capture + 1);
            }
            break;
        case Node::Repeat: {
            uint32_t guard_slot = n.guard >= 0 ? 2u * (_prog.ngroups + 1) + (uint32_t)n.guard : 0;
            bool guarded = n.guard >= 0;
            for (uint64_t i = 0; i < n.min; i++) {
                emit_node(*n.child); // mandatory copies: no guard (an empty iteration is allowed while min > 0)
            }
            if (n.max == Node::kInfinity) {
                // L1: Split L2, L3; L2: [Mark] body [Check]; Jmp L1; L3:
                uint32_t l1 = emit(Op::Split);
                uint32_t l2 = pc();
                if (guarded) {
                    emit(Op::Mark, guard_slot);
                }
                emit_node(*n.child);
                if (guarded) {
                    emit(Op::Check, guard_slot);
                }
                emit(Op::Jmp, l1);
                uint32_t l3 = pc();
                if (n.greedy) { _prog.insts[l1].x = l2; _prog.insts[l1].y = l3; }
                else          { _prog.insts[l1].x = l3; _prog.insts[l1].y = l2; }
            } else if (n.max > n.min) {
                // (body(body(body)?)?)? — every Split's skip target is the common end.
                ::std::vector<uint32_t> splits;
                for (uint64_t i = n.min; i < n.max; i++) {
                    uint32_t s = emit(Op::Split);
                    splits.push_back(s);
                    uint32_t body = pc();
                    if (n.greedy) {
                        _prog.insts[s].x = body;
                    } else {
                        _prog.insts[s].y = body;
                    }
                    if (guarded) {
                        emit(Op::Mark, guard_slot);
                    }
                    emit_node(*n.child);
                    if (guarded) {
                        emit(Op::Check, guard_slot);
                    }
                }
                uint32_t end = pc();
                for (uint32_t s : splits) {
                    if (n.greedy) {
                        _prog.insts[s].y = end;
                    } else {
                        _prog.insts[s].x = end;
                    }
                }
            }
            break;
        }
        }
    }
};

// The first-byte filter. Walk the program
// from its start through everything that consumes no input and collect the bytes the first
// consuming instruction on any path accepts. Assertions and guards (^ $ \b \B, Mark, Check)
// are walked THROUGH as if they always passed, so the set can only be too large, never too
// small. If Match is reachable without consuming a byte the pattern can match the empty
// string and there is no filter. Otherwise a match starting at position p needs in[p] in
// the set — which is all the VM's skip relies on. Time O(|program|), once per compile.
inline void compute_first(Program& prog) {
    const size_t n = prog.insts.size();
    ::std::vector<uint8_t> seen(n, 0);
    ::std::vector<uint32_t> todo;
    todo.push_back(0);
    ByteSet set;
    bool nullable = false;
    while (!todo.empty()) {
        const uint32_t pc = todo.back();
        todo.pop_back();
        if (pc >= n || seen[pc]) {
            continue;
        }
        seen[pc] = 1;
        const Inst& I = prog.insts[pc];
        switch (I.op) {
        case Op::Byte:  set.set((size_t)(I.x & 0xFFu)); break;
        case Op::Any:   set |= yeet_regex_set_any(); break;
        case Op::Class: set |= prog.classes[I.x]; break;
        case Op::Split: todo.push_back(I.x); todo.push_back(I.y); break;
        case Op::Jmp:   todo.push_back(I.x); break;
        case Op::Match: nullable = true; break;
        case Op::Save: case Op::Mark: case Op::Check:
        case Op::Bol: case Op::Eol: case Op::WordB: case Op::NotWordB:
            todo.push_back(pc + 1); break;
        }
    }
    prog.has_first = !nullable && !set.all();
    prog.first_single = -1;
    prog.first = prog.has_first ? set : ByteSet();
    if (prog.has_first && set.count() == 1) {
        for (int c = 0; c < 256; c++) {
            if (set[(size_t)c]) {
                prog.first_single = c;
                break;
            }
        }
    }
}

inline Program compile(const ::std::string& pattern, Flags flags) {
    Parser parser(pattern, flags);
    int groups = 0;
    NodePtr ast = parser.parse(groups);
    Compiler compiler(flags);
    Program prog = compiler.compile(*ast, groups);
    compute_first(prog);
    return prog;
}

// ── VM ────────────────────────────────────────────────────────────────────────

// A capture: byte offsets, or start < 0 when the group did not participate.
struct Span {
    int64_t start = -1;
    int64_t end = -1;
    bool matched() const { return start >= 0; }
};

// (Scorecard strings.regex_*): the same machine with leaner bookkeeping. The
// algorithm, the order threads are visited in and the two-context visit rule (K-1) are
// exactly as before; what changed is how the lists are stored and one skip:
//   * the two lists swap by pointer each byte, not by swapping their arrays;
//   * a thread list is two flat arrays — pcs, and nslots int64 per thread at index × nslots —
//     written in place; it was a vector of {pc, offset} plus a pool grown by range-insert,
//     which cost more per thread than the matching did;
//   * the closure's explicit stack is written through a pointer (it still grows on demand,
//     so its depth never depends on a bound being right);
//   * the two-slot copy (a pattern with no groups) is two word moves, not a memcpy call;
//   * with no thread alive, an unanchored search jumps to the next byte that can begin a
//     match (Program::first, compute_first above) instead of seeding a thread at every byte.
// Measured: 325 -> under 1 instruction per byte scanning for a pattern that is not there;
// where a match can begin at every byte the gain is the bookkeeping alone, 13-21% (Scorecard
// strings.regex_scan_dense, regex_many_matches). A short call — one pattern on a line of
// text — halves, with the per-thread cache of compiled patterns in yeet_core.h. tests/cpp/test_regex_vm_20261211.cpp
// pins the new paths; the differential and adversarial suites pin that answers are unchanged.
class Vm {
public:
    explicit Vm(const Program& prog)
        : _prog(prog), _insts(prog.insts.data()), _nslots(prog.nslots), _mark(2 * prog.insts.size(), 0), _gen(0) {
        _scratch.assign(_nslots, -1);
        _best.assign(_nslots, -1);
        _stack.resize(YEET_CORE_REGEX_VM_INITIAL);
    }

    // The highest-priority match starting at or after `start` (anchored: exactly
    // at `start`). not_null rejects an empty match at `start` (the C++ standard's
    // match_not_null, used by the all-matches loop after an empty match).
    // Writes groups 0…ngroups into `out`. Time O(|program| × (|input| - start)),
    // memory O(|program| × slots); nothing here recurses over the input.
    bool exec(const ::std::string& input, size_t start, bool anchored, bool not_null, ::std::vector<Span>& out) {
        const unsigned char* in = reinterpret_cast<const unsigned char*>(input.data());
        const size_t n = input.size();
        const uint32_t ns = _nslots;
        List* cur = &_cur;     // the two lists change roles each byte: the pointers swap, not the arrays
        List* next = &_next;
        cur->n = 0; next->n = 0;
        bool matched = false;
        // A list is built under one generation: the start thread seeded into _cur
        // at each step joins under _cur's generation, so it dedups against the
        // carried threads and ranks below them (leftmost wins).
        uint32_t gen_cur = next_gen();
        for (size_t pos = start;; pos++) {
            if (!matched && (!anchored || pos == start)) {
                if (cur->n == 0) {
                    // Nothing carried. No match can begin before the next byte in the first
                    // set, and none at the end of the input (the pattern cannot match empty).
                    if (!anchored && _prog.has_first) {
                        pos = skip_to_first(in, pos, n);
                        if (pos >= n) {
                            break;
                        }
                    }
                    gen_cur = next_gen();   // a fresh closure
                }
                for (uint32_t i = 0; i < ns; i++) {
                    _scratch[i] = -1;
                }
                add_thread(*cur, gen_cur, 0, pos, in, n);
            }
            if (cur->n == 0) {
                if (matched || anchored || pos >= n) {
                    break;
                }
                continue;   // nothing alive; the next position seeds a fresh start thread
            }
            uint32_t gen_next = next_gen();
            const size_t live = cur->n;
            const uint32_t* pcs = cur->pc.data();
            const int64_t* pool = cur->pool.data();
            for (size_t t = 0; t < live; t++) {
                const uint32_t pc = pcs[t];
                const int64_t* slots = pool + t * ns;
                const Inst& I = _insts[pc];
                switch (I.op) {
                case Op::Byte:
                    if (pos < n && in[pos] == (unsigned char)I.x) {
                        step(*next, slots, gen_next, pc + 1, pos + 1, in, n);
                    }
                    break;
                case Op::Any:
                    if (pos < n && !yeet_regex_is_line_terminator(in[pos])) {
                        step(*next, slots, gen_next, pc + 1, pos + 1, in, n);
                    }
                    break;
                case Op::Class:
                    if (pos < n && _prog.classes[I.x].test(in[pos])) {
                        step(*next, slots, gen_next, pc + 1, pos + 1, in, n);
                    }
                    break;
                case Op::Match:
                    if (not_null && pos == start) {
                        break; // an empty match here is refused; lower threads go on
                    }
                    matched = true;
                    copy_slots(_best.data(), slots, ns);
                    t = live;   // cut every lower-priority thread
                    break;
                default:
                    break;   // epsilon instructions never sit in a list
                }
            }
            if (pos >= n) {
                break;
            }
            ::std::swap(cur, next);
            next->n = 0;
            gen_cur = gen_next;
            if (cur->n == 0 && (matched || anchored)) {
                break;
            }
        }
        if (!matched) {
            return false;
        }
        out.assign(_prog.ngroups + 1, Span{});
        for (uint32_t g = 0; g <= _prog.ngroups; g++) {
            int64_t s = _best[2 * g], e = _best[2 * g + 1];
            if (s >= 0 && e >= 0) { out[g].start = s; out[g].end = e; }
        }
        return true;
    }

private:
    struct List {   // thread t: instruction pc[t], slots pool[t × nslots … + nslots)
        ::std::vector<uint32_t> pc;
        ::std::vector<int64_t> pool;
        size_t n = 0;     // threads in the list
        size_t cap = 0;   // threads the two arrays have room for
    };
    struct Frame {   // the explicit DFS stack of add_thread: a pc to visit, or a slot to restore
        uint32_t pc;            // for a restore frame: 1 when the slot was written by a Mark
        int32_t restore_slot;   // -1: visit pc; else restore _scratch[restore_slot] = value
        int64_t value;
    };

    const Program& _prog;
    const Inst* _insts;
    uint32_t _nslots;
    ::std::vector<uint32_t> _mark;
    uint32_t _gen;
    List _cur, _next;
    ::std::vector<int64_t> _scratch;
    ::std::vector<int64_t> _best;      // the winning thread's slots for the exec in progress
    ::std::vector<Frame> _stack;

    uint32_t next_gen() {
        if (_gen == ~uint32_t(0)) { ::std::fill(_mark.begin(), _mark.end(), 0); _gen = 0; }
        return ++_gen;
    }

    // A thread's slots. Two (a pattern with no group and no guarded loop) is by far the
    // commonest count and is copied as two words; a call to memcpy cost more than that.
    static void copy_slots(int64_t* dst, const int64_t* src, uint32_t ns) {
        if (ns == 2) { dst[0] = src[0]; dst[1] = src[1];
        } else {
            ::std::memcpy(dst, src, (size_t)ns * sizeof(int64_t));
        }
    }

    // The first position at or after `pos` whose byte can begin a match, or n.
    size_t skip_to_first(const unsigned char* in, size_t pos, size_t n) const {
        if (pos >= n) {
            return n;
        }
        if (_prog.first_single >= 0) {
            const void* hit = ::std::memchr(in + pos, _prog.first_single, n - pos);
            return hit ? (size_t)(static_cast<const unsigned char*>(hit) - in) : n;
        }
        const ByteSet& first = _prog.first;
        while (pos < n && !first[in[pos]]) {
            pos++;
        }
        return pos;
    }

    // Room for one more thread. A list holds at most two threads per instruction (one per
    // context, K-1), but the arrays grow on demand so memory follows what a search uses.
    void grow(List& list) {
        const size_t cap = list.cap ? list.cap * 2 : (size_t)YEET_CORE_REGEX_VM_INITIAL;
        list.pc.resize(cap);
        list.pool.resize(cap * (size_t)_nslots);
        list.cap = cap;
    }

    // Follow a stepped thread into the next list from `pc` with its slots.
    void step(List& into, const int64_t* slots, uint32_t gen, uint32_t pc, size_t pos, const unsigned char* in, size_t n) {
        copy_slots(_scratch.data(), slots, _nslots);
        add_thread(into, gen, pc, pos, in, n);
    }

    // The epsilon closure from pc at `pos`, appended to `list` in priority order
    // (Split's x before its y). Save and Mark write _scratch and push a restore so
    // siblings see the original value — Cox's save/restore, with an explicit stack so the
    // recursion depth never depends on the program (RE2 does the same).
    //
    // an instruction is visited once per generation IN EACH OF
    // TWO CONTEXTS, not once. The contexts are "an iteration begun at this position"
    // (a Mark has been passed on the way here) and "not". One visit in all was wrong:
    // in /(.*?)*/ the closure after the first byte reaches the inner lazy loop in the old
    // iteration, follows its exit round the outer loop into a NEW iteration, and arrives
    // at the same inner instructions again — with a different guard, and ahead in
    // priority of what the first visit still has to explore. Dropping that second
    // arrival lost the thread that continues the match, so the engine reported the first
    // byte ("a") where ECMAScript matches the whole input. The second context cannot
    // loop: its Check fails at this position, so each instruction is entered at most
    // twice and the time bound is unchanged up to that factor.
    void add_thread(List& list, uint32_t gen, uint32_t pc0, size_t pos, const unsigned char* in, size_t n) {
        Frame* stk = _stack.data();
        size_t cap = _stack.size();
        size_t sp = 0;
        // push: at most two per frame popped, so one check per frame keeps two slots free
        stk[sp++] = Frame{pc0, -1, 0};
        uint32_t* const mark = _mark.data();
        int64_t* const scratch = _scratch.data();
        const Inst* const insts = _insts;
        const uint32_t ns = _nslots;
        // the list's fields live in locals for the walk (the stores below go through
        // pointers the compiler must otherwise assume alias them) and are written back once
        size_t ln = list.n, lcap = list.cap;
        uint32_t* lpc = list.pc.data();
        int64_t* lpool = list.pool.data();
        uint32_t fresh = 0;   // Marks passed on the current path
        while (sp != 0) {
            const Frame f = stk[--sp];
            if (f.restore_slot >= 0) { scratch[(size_t)f.restore_slot] = f.value;
                if (f.pc == 1) {
                    --fresh;
                }
                continue;
            }
            if (sp + 2 > cap) { _stack.resize(cap * 2); stk = _stack.data(); cap = _stack.size(); }
            const uint32_t pc = f.pc;
            const Inst& I = insts[pc];
            if (I.op != Op::Check) {   // Check's outcome differs per thread: it owns nothing, pc+1 does
                const size_t key = 2 * (size_t)pc + (fresh ? 1 : 0);
                if (mark[key] == gen) {
                    continue;
                }
                mark[key] = gen;
            }
            switch (I.op) {
            case Op::Jmp:
                stk[sp++] = Frame{I.x, -1, 0};
                break;
            case Op::Split:
                stk[sp++] = Frame{I.y, -1, 0};   // second
                stk[sp++] = Frame{I.x, -1, 0};   // first (LIFO)
                break;
            case Op::Save:
                stk[sp++] = Frame{0, (int32_t)I.x, scratch[I.x]};   // restore after the subtree
                scratch[I.x] = (int64_t)pos;
                stk[sp++] = Frame{pc + 1, -1, 0};
                break;
            case Op::Mark:
                stk[sp++] = Frame{1, (int32_t)I.x, scratch[I.x]};   // restore, and leave the new-iteration context
                scratch[I.x] = (int64_t)pos;
                ++fresh;
                stk[sp++] = Frame{pc + 1, -1, 0};
                break;
            case Op::Check:
                if (scratch[I.x] != (int64_t)pos) {
                    stk[sp++] = Frame{pc + 1, -1, 0};
                }
                break;
            case Op::Bol:
                if (pos == 0 || (_prog.flags.multiline && yeet_regex_is_line_terminator(in[pos - 1]))) {
                    stk[sp++] = Frame{pc + 1, -1, 0};
                }
                break;
            case Op::Eol:
                if (pos == n || (_prog.flags.multiline && yeet_regex_is_line_terminator(in[pos]))) {
                    stk[sp++] = Frame{pc + 1, -1, 0};
                }
                break;
            case Op::WordB:
            case Op::NotWordB: {
                bool before = pos > 0 && yeet_regex_is_word(in[pos - 1]);
                bool after = pos < n && yeet_regex_is_word(in[pos]);
                bool boundary = before != after;
                if (boundary == (I.op == Op::WordB)) {
                    stk[sp++] = Frame{pc + 1, -1, 0};
                }
                break;
            }
            case Op::Byte: case Op::Any: case Op::Class: case Op::Match: {
                if (ln == lcap) {
                    list.n = ln;
                    grow(list);
                    lcap = list.cap; lpc = list.pc.data(); lpool = list.pool.data();
                }
                lpc[ln] = pc;
                int64_t* dst = lpool + ln * (size_t)ns;
                copy_slots(dst, scratch, ns);
                ++ln;
                break;
            }
            }
        }
        list.n = ln;
    }
};

// ── All matches ───────────────────────────────────────────────────────────────

// Every non-overlapping match, left to right, with std::regex_iterator's exact
// stepping rule ([re.regiter.incr]): after a non-empty match the search resumes
// at its end; after an empty match at p, first a NON-empty match anchored at p
// is tried, then the search resumes at p + 1; an empty match at the end of the
// input is the last. Each element is groups 0…ngroups.
// Every non-overlapping match, left to right, handed to `each(spans)` as it is found.
// (: the walk used to exist only as find_all, which builds a vector of vectors —
// one allocation per match that the String API then copied out of and threw away. A
// pattern that matches at every position of a few MiB makes millions of matches.)
template <class Each>
inline void for_each_match(const Program& prog, const ::std::string& input, Each&& each) {
    Vm vm(prog);
    ::std::vector<Span> m;
    const size_t n = input.size();
    if (!vm.exec(input, 0, false, false, m)) {
        return;
    }
    while (true) {
        each(static_cast<const ::std::vector<Span>&>(m));
        const Span whole = m[0];
        size_t next;
        if (whole.end == whole.start) {
            if ((size_t)whole.end >= n) {
                break;
            }
            if (vm.exec(input, (size_t)whole.end, true, true, m)) {
                continue;
            }
            next = (size_t)whole.end + 1;
        } else {
            next = (size_t)whole.end;
        }
        if (!vm.exec(input, next, false, false, m)) {
            break;
        }
    }
}

inline ::std::vector<::std::vector<Span>> find_all(const Program& prog, const ::std::string& input) {
    ::std::vector<::std::vector<Span>> out;
    for_each_match(prog, input, [&out](const ::std::vector<Span>& m) { out.push_back(m); });
    return out;
}

}  // namespace Yeet::Core::regex
