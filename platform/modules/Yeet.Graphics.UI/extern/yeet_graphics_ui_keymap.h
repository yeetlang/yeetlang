// yeet_graphics_ui_keymap.h — the user's keyboard layout, for the windowed UI.
// SPDX-License-Identifier: GPL-3.0-or-later WITH Yeet-Runtime-Library-Exception-1.0
// Part of the Yeet Runtime Library: GPLv3 with the Yeet Runtime Library Exception
// (LICENSE.RUNTIME-EXCEPTION at the repository root). A program built with Yeet may
// include this code and be distributed under terms of its author's choice.
//
// use libxkbcommon).
//
// The window turned X keycodes into key names with a table that is a US QWERTY
// keyboard. A keycode is a position, not a letter: on a German keyboard the key that
// types "z" was delivered as "y", an AZERTY "a" as "q", and no layout's accented
// letters, dead keys or AltGr level existed at all.
//
// libxkbcommon (MIT licence) is what every toolkit uses to ask the X server for the
// real keymap. It is loaded here AT RUN TIME — dlopen of libxkbcommon.so.0 and
// libxkbcommon-x11.so.0 — rather than linked:
//   • the platform's builds gain no new headers, packages or link flags, so a machine
//     that builds today builds tomorrow;
//   • a desktop has both libraries already (GTK and Qt need them);
//   • where they are missing, or the server has no XKB, `ok()` is false and the window
//     falls back to the US table it always used — nothing gets worse.
// The handful of functions used are declared below by hand; they are libxkbcommon's
// stable C ABI (unchanged since 0.5).
#pragma once
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <string>
#include <dlfcn.h>

struct xcb_connection_t;

namespace Yeet::Graphics::UI {

// One key press, translated.
struct UIKey {
    ::std::string name;         // "a", "é", "Left", "F5", "Space" …; "" = a key with no name of its own (a modifier)
    bool          named = false; // a named key (Left, Return, F1, Space) rather than a character
    bool          swallow = false; // part of a dead-key / Compose sequence: deliver nothing
    uint32_t      sym = 0;       // the X keysym (0 from the fallback table)
};

class UIKeymap {
public:
    // keysyms the window cares about (X11/keysymdef.h values)
    enum : uint32_t {
        K_BackSpace = 0xff08, K_Tab = 0xff09, K_Return = 0xff0d, K_Escape = 0xff1b, K_Delete = 0xffff,
        K_Home = 0xff50, K_Left = 0xff51, K_Up = 0xff52, K_Right = 0xff53, K_Down = 0xff54,
        K_Prior = 0xff55, K_Next = 0xff56, K_End = 0xff57, K_Insert = 0xff63,
        K_KP_Enter = 0xff8d, K_KP_Home = 0xff95, K_KP_Left = 0xff96, K_KP_Up = 0xff97, K_KP_Right = 0xff98,
        K_KP_Down = 0xff99, K_KP_Prior = 0xff9a, K_KP_Next = 0xff9b, K_KP_End = 0xff9c, K_KP_Delete = 0xff9f,
        K_F1 = 0xffbe, K_F12 = 0xffc9, K_Caps_Lock = 0xffe5, K_Alt_L = 0xffe9, K_Alt_R = 0xffea,
        K_ISO_Left_Tab = 0xfe20, K_space = 0x20,
    };

    UIKeymap() = default;
    UIKeymap(const UIKeymap&) = delete;
    UIKeymap& operator=(const UIKeymap&) = delete;
    ~UIKeymap() { _drop(); if (_ctx) _f.context_unref(_ctx); }

    // Ask the server for its keymap. False (and ok() stays false) if the libraries or
    // the XKB extension are not there.
    bool attach(xcb_connection_t* conn) {
        if (!conn || ::getenv("YEET_UI_NO_XKB")) return false;    // the variable forces the US table (for tests)
        if (!_load()) return false;
        if (!_ctx) _ctx = _f.context_new(0);
        if (!_ctx) return false;
        if (!_f.x11_setup(conn, 1, 0, 0, nullptr, nullptr, nullptr, nullptr)) return false;
        _conn = conn;
        return refresh();
    }
    // Fetch the keymap again (the user may have changed layout since).
    bool refresh() {
        if (!_conn || !_ctx) return false;
        int32_t dev = _f.x11_device(_conn);
        if (dev < 0) return false;
        void* km = _f.x11_keymap(_ctx, _conn, dev, 0);
        if (!km) return false;
        void* st = _f.state_new(km);
        if (!st) { _f.keymap_unref(km); return false; }
        _drop_map();
        _keymap = km; _state = st;
        if (!_compose_tried) {
            _compose_tried = true;
            // dead keys and Compose sequences come from the locale's table
            const char* loc = ::getenv("LC_ALL");
            if (!loc || !*loc) loc = ::getenv("LC_CTYPE");
            if (!loc || !*loc) loc = ::getenv("LANG");
            if (!loc || !*loc || !::strcmp(loc, "C") || !::strcmp(loc, "POSIX")) loc = "en_US.UTF-8";
            if (_f.compose_table_new) {
                _ctable = _f.compose_table_new(_ctx, loc, 0);
                if (!_ctable && ::strcmp(loc, "en_US.UTF-8")) _ctable = _f.compose_table_new(_ctx, "en_US.UTF-8", 0);
                if (_ctable) _cstate = _f.compose_state_new(_ctable, 0);
            }
        }
        return true;
    }
    bool ok() const { return _state != nullptr; }

    // Translate a key press. `state` is the event's modifier field: the low byte is the
    // modifiers held, bits 13-14 the active layout group.
    UIKey translate(uint8_t keycode, uint16_t state) {
        UIKey k;
        if (!ok()) return k;
        const uint32_t mods  = state & 0xffu;
        const uint32_t group = (state >> 13) & 0x3u;
        const bool ctrl = (mods & 0x4u) != 0, alt = (mods & 0x8u) != 0;
        // Control turns "c" into a control character; the name wanted is "c" (the window
        // adds "Ctrl+"), so look the key up without it.
        _f.state_update_mask(_state, mods & ~0x4u, 0, 0, group, 0, 0);
        k.sym = _f.state_one_sym(_state, keycode);
        // In the middle of a dead-key sequence the next key belongs to it, whatever it is:
        // dead-acute then Space is the accent itself. Otherwise a named key (Left, Return,
        // Space) is just that key.
        const bool composing = _cstate && _f.compose_status(_cstate) == 1;
        if (!composing || ctrl || alt) {
            if (const char* n = _named(k.sym)) {
                if (_cstate) _f.compose_reset(_cstate);
                k.name = n; k.named = true; return k;
            }
        }
        // dead keys / Compose (not while a shortcut modifier is held)
        if (_cstate && !ctrl && !alt && k.sym != 0) {
            if (_f.compose_feed(_cstate, k.sym) == 1 /* accepted */) {
                int status = _f.compose_status(_cstate);
                if (status == 1 /* composing */) { k.swallow = true; return k; }
                if (status == 2 /* composed */) {
                    char buf[64] = {0};
                    int n = _f.compose_utf8(_cstate, buf, sizeof buf);
                    _f.compose_reset(_cstate);
                    if (n > 0 && n < (int)sizeof buf) { k.name.assign(buf, (size_t)n); return k; }
                    k.swallow = true; return k;
                }
                if (status == 3 /* cancelled */) { _f.compose_reset(_cstate); k.swallow = true; return k; }
            }
        }
        if (const char* n = _named(k.sym)) { k.name = n; k.named = true; return k; }   // (a named key the sequence ignored)
        char buf[16] = {0};
        int n = _f.state_utf8(_state, keycode, buf, sizeof buf);
        if (n > 0 && n < (int)sizeof buf) k.name.assign(buf, (size_t)n);
        // A shortcut on a layout with no Latin letters (Ctrl+C on a Russian keyboard is
        // the key marked "с"): use the Latin letter that key has in another layout.
        if (ctrl && (k.name.empty() || (unsigned char)k.name[0] >= 0x80) && _f.keymap_num_layouts && _f.keymap_syms_by_level) {
            uint32_t layouts = _f.keymap_num_layouts(_keymap, keycode);
            for (uint32_t l = 0; l < layouts && l < 8; ++l) {
                const uint32_t* syms = nullptr;
                int ns = _f.keymap_syms_by_level(_keymap, keycode, l, 0, &syms);
                if (ns == 1 && syms && ((syms[0] >= 'a' && syms[0] <= 'z') || (syms[0] >= '0' && syms[0] <= '9'))) {
                    k.name.assign(1, (char)syms[0]); k.sym = syms[0]; break;
                }
            }
        }
        // a modifier on its own, or a key with no character: nothing to name here — the
        // window gives it its "#<keycode>" name, as the table did
        if (!k.name.empty() && (unsigned char)k.name[0] < 0x20) k.name.clear();
        if (k.name == "\x7f") k.name.clear();
        return k;
    }

private:
    static const char* _named(uint32_t s) {
        switch (s) {
            case K_Escape: return "Escape";       case K_BackSpace: return "Backspace";
            case K_Tab: case K_ISO_Left_Tab: return "Tab";
            case K_Return: case K_KP_Enter: return "Return";
            case K_space: return "Space";         case K_Caps_Lock: return "CapsLock";
            case K_Delete: case K_KP_Delete: return "Delete";
            case K_Home: case K_KP_Home: return "Home";     case K_End: case K_KP_End: return "End";
            case K_Prior: case K_KP_Prior: return "PageUp"; case K_Next: case K_KP_Next: return "PageDown";
            case K_Up: case K_KP_Up: return "Up";           case K_Down: case K_KP_Down: return "Down";
            case K_Left: case K_KP_Left: return "Left";     case K_Right: case K_KP_Right: return "Right";
            default: break;
        }
        static const char* const fkeys[] = {"F1","F2","F3","F4","F5","F6","F7","F8","F9","F10","F11","F12"};
        if (s >= K_F1 && s <= K_F12) return fkeys[s - K_F1];
        return nullptr;
    }

    // libxkbcommon's functions, found at run time
    struct Fns {
        void* (*context_new)(int) = nullptr;
        void  (*context_unref)(void*) = nullptr;
        int   (*x11_setup)(xcb_connection_t*, uint16_t, uint16_t, int, uint16_t*, uint16_t*, uint8_t*, uint8_t*) = nullptr;
        int32_t (*x11_device)(xcb_connection_t*) = nullptr;
        void* (*x11_keymap)(void*, xcb_connection_t*, int32_t, int) = nullptr;
        void  (*keymap_unref)(void*) = nullptr;
        void* (*state_new)(void*) = nullptr;
        void  (*state_unref)(void*) = nullptr;
        int   (*state_update_mask)(void*, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t) = nullptr;
        uint32_t (*state_one_sym)(void*, uint32_t) = nullptr;
        int   (*state_utf8)(void*, uint32_t, char*, size_t) = nullptr;
        uint32_t (*keymap_num_layouts)(void*, uint32_t) = nullptr;                              // optional
        int   (*keymap_syms_by_level)(void*, uint32_t, uint32_t, uint32_t, const uint32_t**) = nullptr;   // optional
        void* (*compose_table_new)(void*, const char*, int) = nullptr;                          // optional (0.5+)
        void  (*compose_table_unref)(void*) = nullptr;
        void* (*compose_state_new)(void*, int) = nullptr;
        void  (*compose_state_unref)(void*) = nullptr;
        int   (*compose_feed)(void*, uint32_t) = nullptr;
        int   (*compose_status)(void*) = nullptr;
        int   (*compose_utf8)(void*, char*, size_t) = nullptr;
        void  (*compose_reset)(void*) = nullptr;
    };
    static Fns& _fns() { static Fns f; return f; }
    Fns& _f = _fns();

    static bool _load() {
        static int state = 0;                     // 0 = not tried, 1 = loaded, -1 = not available
        if (state) return state > 0;
        state = -1;
        void* core = ::dlopen("libxkbcommon.so.0", RTLD_NOW | RTLD_LOCAL);
        void* x11  = ::dlopen("libxkbcommon-x11.so.0", RTLD_NOW | RTLD_LOCAL);
        if (!core || !x11) return false;
        Fns& f = _fns();
        bool all = true;
        auto need = [&](void* lib, const char* name, void* slot) {
            void* p = ::dlsym(lib, name); if (!p) all = false; ::memcpy(slot, &p, sizeof p); };
        auto want = [&](void* lib, const char* name, void* slot) {
            void* p = ::dlsym(lib, name); ::memcpy(slot, &p, sizeof p); };
        need(core, "xkb_context_new", &f.context_new);
        need(core, "xkb_context_unref", &f.context_unref);
        need(x11,  "xkb_x11_setup_xkb_extension", &f.x11_setup);
        need(x11,  "xkb_x11_get_core_keyboard_device_id", &f.x11_device);
        need(x11,  "xkb_x11_keymap_new_from_device", &f.x11_keymap);
        need(core, "xkb_keymap_unref", &f.keymap_unref);
        need(core, "xkb_state_new", &f.state_new);
        need(core, "xkb_state_unref", &f.state_unref);
        need(core, "xkb_state_update_mask", &f.state_update_mask);
        need(core, "xkb_state_key_get_one_sym", &f.state_one_sym);
        need(core, "xkb_state_key_get_utf8", &f.state_utf8);
        want(core, "xkb_keymap_num_layouts_for_key", &f.keymap_num_layouts);
        want(core, "xkb_keymap_key_get_syms_by_level", &f.keymap_syms_by_level);
        want(core, "xkb_compose_table_new_from_locale", &f.compose_table_new);
        want(core, "xkb_compose_table_unref", &f.compose_table_unref);
        want(core, "xkb_compose_state_new", &f.compose_state_new);
        want(core, "xkb_compose_state_unref", &f.compose_state_unref);
        want(core, "xkb_compose_state_feed", &f.compose_feed);
        want(core, "xkb_compose_state_get_status", &f.compose_status);
        want(core, "xkb_compose_state_get_utf8", &f.compose_utf8);
        want(core, "xkb_compose_state_reset", &f.compose_reset);
        if (!(f.compose_table_new && f.compose_table_unref && f.compose_state_new && f.compose_state_unref
              && f.compose_feed && f.compose_status && f.compose_utf8 && f.compose_reset))
            f.compose_table_new = nullptr;        // all of Compose, or none of it
        if (all) state = 1;
        return all;
    }
    void _drop_map() {
        if (_state)  { _f.state_unref(_state);   _state = nullptr; }
        if (_keymap) { _f.keymap_unref(_keymap); _keymap = nullptr; }
    }
    void _drop() {
        _drop_map();
        if (_cstate) { _f.compose_state_unref(_cstate); _cstate = nullptr; }
        if (_ctable) { _f.compose_table_unref(_ctable); _ctable = nullptr; }
    }

    xcb_connection_t* _conn = nullptr;
    void* _ctx = nullptr; void* _keymap = nullptr; void* _state = nullptr;
    void* _ctable = nullptr; void* _cstate = nullptr;
    bool  _compose_tried = false;
};

}  // namespace Yeet::Graphics::UI
