// yeet_core.cpp
// SPDX-License-Identifier: GPL-3.0-or-later WITH Yeet-Runtime-Library-Exception-1.0
// Part of the Yeet Runtime Library: GPLv3 with the Yeet Runtime Library Exception
// (LICENSE.RUNTIME-EXCEPTION at the repository root). A program built with Yeet may
// include this code and be distributed under terms of its author's choice.
#include "yeet_core.h"

// POSIX terminal control for Console::readPassword / raw-mode key input.
#include <termios.h>
#include <unistd.h>
#include <sys/select.h>
#include <sys/ioctl.h>   // TERM-1: TIOCGWINSZ window size
#include <fcntl.h>       // TERM-6: self-pipe flags (O_NONBLOCK, FD_CLOEXEC)
#include <cstdlib>

namespace Yeet::Core {

// ── Console output bridges ────────────────────────────────────────────────
// Declared in yeet_core.h; defined here where ConsoleStream is complete.
// All Console output flows through the stdout/stderr ConsoleStream singletons,
// so it is individually lock-atomic and shares one buffering layer. A
// newline-terminated write flushes (matching the old std::endl); a
// non-terminated write does not.
void _console_write_out(const ::std::string& s, bool newline) {
    auto st = ConsoleStream::stdout_stream();
    if (newline) { st->writeLine(s); st->flush(); }
    else         { st->writeText(s); }
}
void _console_write_err(const ::std::string& s, bool newline) {
    auto st = ConsoleStream::stderr_stream();
    if (newline) { st->writeLine(s); st->flush(); }
    else         { st->writeText(s); }
}
void _console_flush_out() { ConsoleStream::stdout_stream()->flush(); }

void Console::printLines(const ::std::vector<Value>& lines) {
    for (const auto& item : lines) {
        _console_write_out(item.toString(), true);
    }
    }

void Console::printAll(const ::std::vector<Value>& parts) {
    for (const auto& item : parts) {
        _console_write_out(item.toString(), false);
    }
    }

void ConsoleStream::writeLines(const ::std::vector<Value>& lines) {
    ::std::lock_guard<::std::mutex> _g(_mtx);
    for (const auto& v : lines) { ::std::string s = v.toString(); _raw(s.data(), s.size()); _raw("\n", 1); }
}
void ConsoleStream::writeAll(const ::std::vector<Value>& parts) {
    ::std::lock_guard<::std::mutex> _g(_mtx);
    for (const auto& v : parts) { ::std::string s = v.toString(); _raw(s.data(), s.size()); }
}

// before a line read blocks in std::cin, wait for fd 0 THROUGH the calling
// lane (rt::yeet_blocking_wait): the lane keeps serving the calls that reach it while stdin is
// quiet, instead of leaving a worker parked for the length of the read. Bytes std::cin has
// already buffered make the wait unnecessary; on a TTY the read may still block between the
// first keystroke and Enter (human-rate; not the hang this closes).
static void _stdin_wait_via_lane() {
    if (::std::cin.rdbuf() && ::std::cin.rdbuf()->in_avail() > 0) {
        return;
    }
    ::Yeet::Core::rt::yeet_blocking_wait(STDIN_FILENO, POLLIN, -1);
}

::std::optional<::std::string> Console::readLine() {
        _console_flush_out();   // output no longer flows through std::cout, so
                                // flush any pending prompt before blocking on input
        _stdin_wait_via_lane();
        ::std::string line;
        if (::std::getline(::std::cin, line)) {
            return line;
        }
        return ::std::nullopt;
    }

::std::optional<::std::string> Console::prompt(const ::std::string& msg) {
        _console_write_out(msg, false);
        _console_flush_out();
        _stdin_wait_via_lane();
        ::std::string line;
        if (::std::getline(::std::cin, line)) {
            return line;
        }
        return ::std::nullopt;
    }

::std::vector<::std::string> Console::readLines() {
        _console_flush_out();
        ::std::vector<::std::string> result;
        ::std::string line;
        for (;;) {
            _stdin_wait_via_lane();
            if (!::std::getline(::std::cin, line)) {
                break;
            }
            result.push_back(line);
        }
        return result;
    }

// ---- Interactive terminal input --------------------------------------------
namespace {
    ::termios g_orig_termios;
    bool      g_raw_active = false;
    bool      g_termios_saved = false;
    bool      g_atexit_registered = false;

    // TERM-9: the descriptor the interactive key path reads from and puts in raw mode. STDIN by
    // default; [Console terminalInput] opens the controlling terminal (/dev/tty) and points this
    // at it, so a program whose stdin is a pipe (`find | picker`) can still read keys. Line reads
    // (readLine) and readPassword stay on std::cin.
    int       g_input_fd = STDIN_FILENO;
    // TERM-5: which opt-in input modes are on, so _yeet_restore_terminal disables exactly those.
    unsigned  g_input_modes = 0;   // bit 1 paste (?2004), 2 mouse (?1000/1002/1006), 4 focus (?1004)

    // TERM-6 / TERM-7: the raw termios actually applied (so SIGCONT can re-apply it on resume),
    // the job-control self-pipe (handlers write one byte; readKey polls the read end beside
    // stdin), and the coalesced resize / resume flags set from the async-signal-safe handlers.
    ::termios          g_raw_termios;
    ::std::atomic<int> g_resize_pending{0};   // SIGWINCH (or a resume) seen; one RESIZE token owed
    ::std::atomic<int> g_resume_pending{0};   // SIGCONT seen after a stop; re-arm the terminal
    int                g_sig_pipe[2] = {-1, -1};
    bool               g_job_signals_installed = false;

    void restore_termios_atexit() {
        if (g_raw_active && g_termios_saved) {
            ::tcsetattr(g_input_fd, TCSAFLUSH, &g_orig_termios);
            g_raw_active = false;
        }
    }

    // TERM-2: SIGINT / SIGTERM / SIGHUP take the default action — the process
    // dies without running atexit — so a HUD interrupted with Ctrl-C would leave the
    // terminal on the alternate screen or in raw mode. The first time the program changes
    // the terminal, install a handler for the three that restores it (signal-safe: tcsetattr
    // and constant writes) and then re-raises the signal with the default disposition, so
    // the exit status is still "killed by SIGINT". A disposition the program (or a Yeet
    // Signal wait, which BLOCKS the signal instead) already set is left alone.
    bool g_term_signals_installed = false;
    void restore_terminal_and_reraise(int sig) {
        _yeet_restore_terminal();
        ::signal(sig, SIG_DFL);
        ::raise(sig);
    }

    // TERM-6 / TERM-7 forward declarations (defined after the alternate-screen state, where the
    // alt-fd list is in scope). _yeet_suspend_terminal is like _yeet_restore_terminal but KEEPS the
    // alt-fd / raw tracking so resume can re-apply it. _term_handle_resume re-applies raw mode and
    // the alternate screen(s) in normal (non-handler) context after a SIGCONT. _term_wait_key_event
    // is readKey's cooperative wait on stdin + the signal self-pipe.
    void _term_handle_resume();
    int  _term_wait_key_event(int64_t timeout_ms);

    // Re-install the SIGTSTP handler (it reset itself to SIG_DFL before re-raising, so a second
    // Ctrl-Z after resume is handled too). Async-signal-safe: sigaction only.
    void _term_sigtstp_handler(int sig);
    void _term_reinstall_tstp() {
        struct sigaction sa{};
        sa.sa_handler = _term_sigtstp_handler;
        ::sigemptyset(&sa.sa_mask);
        sa.sa_flags = 0;
        ::sigaction(SIGTSTP, &sa, nullptr);
    }

    // SIGWINCH (resize) and SIGCONT (resume) handler: async-signal-safe — set a coalesced flag and
    // nudge the self-pipe so a readKey parked in poll wakes. SIGCONT additionally arms the resume
    // flag (readKey re-applies raw/alt in normal context) and re-installs the TSTP handler.
    void _term_job_handler(int sig) {
        if (sig == SIGWINCH) {
            g_resize_pending.store(1, ::std::memory_order_release);
        } else {                                        // SIGCONT
            g_resume_pending.store(1, ::std::memory_order_release);
            g_resize_pending.store(1, ::std::memory_order_release);   // force a repaint on resume
            _term_reinstall_tstp();
        }
        if (g_sig_pipe[1] >= 0) { char b = 1; ssize_t n = ::write(g_sig_pipe[1], &b, 1); (void)n; }
    }

    // SIGTSTP (Ctrl-Z / kill -TSTP): restore the terminal for the shell, then stop for real by
    // re-raising with the default disposition. The SIGCONT handler re-arms everything on resume.
    // Async-signal-safe: _yeet_suspend_terminal is writes + tcsetattr only.
    void _term_sigtstp_handler(int sig) {
        _yeet_suspend_terminal();
        ::signal(sig, SIG_DFL);
        ::raise(sig);
    }

    // Read one byte (blocking). Returns -1 on EOF/error.
    int read_byte() {
        unsigned char c;
        ssize_t n = ::read(g_input_fd, &c, 1);
        if (n <= 0) {
            return -1;
        }
        return (int)c;
    }

    // Wait up to `ms` for input to be ready (used to disambiguate a lone ESC).
    bool input_ready(int ms) {
        fd_set fds; FD_ZERO(&fds); FD_SET(g_input_fd, &fds);
        ::timeval tv; tv.tv_sec = ms / 1000; tv.tv_usec = (ms % 1000) * 1000;
        return ::select(g_input_fd + 1, &fds, nullptr, nullptr, &tv) > 0;
    }
}

namespace {
    int  g_touched_fds[8];
    int  g_touched_count = 0;
    bool g_touched_atexit = false;
    void write_all_fd_(int fd, const char* p, size_t n) {
        while (n > 0) { ssize_t w = ::write(fd, p, n);
            if (w <= 0) {
                return;
            }
            p += w;
            n -= (size_t)w;
        }
    }
}

void _yeet_restore_terminal() noexcept {
    _yeet_leave_alternate_screens();
    static const char sane[] = "\x1b[0m\x1b[?25h";   // attributes off, cursor shown
    for (int i = 0; i < g_touched_count; ++i) {
        write_all_fd_(g_touched_fds[i], sane, sizeof(sane) - 1);
        // TERM-5: disable whichever opt-in input modes were turned on, so the terminal is never
        // left reporting mouse/paste/focus. Async-signal-safe: constant writes only.
        if (g_input_modes & 1) {
            write_all_fd_(g_touched_fds[i], "\x1b[?2004l", 8);
        }
        if (g_input_modes & 2) {
            write_all_fd_(g_touched_fds[i], "\x1b[?1006l\x1b[?1002l\x1b[?1000l", 24);
        }
        if (g_input_modes & 4) {
            write_all_fd_(g_touched_fds[i], "\x1b[?1004l", 8);
        }
    }
    restore_termios_atexit();
}

void _yeet_terminal_touched(int fd) noexcept {
    for (int i = 0; i < g_touched_count; ++i) {
        if (g_touched_fds[i] == fd) {
            _yeet_install_terminal_restore_signals();
            return;
        }
    }
    if (g_touched_count < 8) {
        g_touched_fds[g_touched_count++] = fd;
    }
    if (!g_touched_atexit) { g_touched_atexit = true; ::std::atexit([]{ _yeet_restore_terminal(); }); }
    _yeet_install_terminal_restore_signals();
}

void _yeet_install_terminal_restore_signals() {
    if (!g_term_signals_installed) {
        g_term_signals_installed = true;
        for (int sig : { SIGINT, SIGTERM, SIGHUP }) {
            struct sigaction cur{};
            if (::sigaction(sig, nullptr, &cur) != 0) {
                continue;
            }
            if (cur.sa_handler != SIG_DFL) {
                continue; // the program's own handler wins
            }
            struct sigaction sa{};
            sa.sa_handler = restore_terminal_and_reraise;
            ::sigemptyset(&sa.sa_mask);
            sa.sa_flags = 0;
            ::sigaction(sig, &sa, nullptr);
        }
    }
    // TERM-6 / TERM-7: resize + job control. Created once, alongside the restore signals, so the
    // self-pipe exists before readKey waits. SIGWINCH/SIGTSTP/SIGCONT are installed only over the
    // default disposition (a program's own handler, or a Yeet Signal wait that blocks them, wins).
    if (!g_job_signals_installed) {
        g_job_signals_installed = true;
        if (g_sig_pipe[0] < 0 && ::pipe(g_sig_pipe) == 0) {
            for (int i = 0; i < 2; ++i) {
                int fl = ::fcntl(g_sig_pipe[i], F_GETFL, 0);
                if (fl >= 0) {
                    ::fcntl(g_sig_pipe[i], F_SETFL, fl | O_NONBLOCK);
                }
                int fd = ::fcntl(g_sig_pipe[i], F_GETFD, 0);
                if (fd >= 0) {
                    ::fcntl(g_sig_pipe[i], F_SETFD, fd | FD_CLOEXEC);
                }
            }
        }
        struct { int sig; void (*h)(int); } job[] = {
            { SIGWINCH, _term_job_handler },
            { SIGCONT,  _term_job_handler },
            { SIGTSTP,  _term_sigtstp_handler },
        };
        for (auto& j : job) {
            struct sigaction cur{};
            if (::sigaction(j.sig, nullptr, &cur) != 0) {
                continue;
            }
            if (cur.sa_handler != SIG_DFL) {
                continue; // the program's own handler wins
            }
            struct sigaction sa{};
            sa.sa_handler = j.h;
            ::sigemptyset(&sa.sa_mask);
            // SIGWINCH/SIGCONT may restart other blocking syscalls; our own wait is woken by the
            // self-pipe, not EINTR. SIGTSTP re-raises the default, so its flags do not matter.
            sa.sa_flags = (j.sig == SIGTSTP) ? 0 : SA_RESTART;
            ::sigaction(j.sig, &sa, nullptr);
        }
    }
}

::std::optional<::std::string> Console::readPassword(const ::std::string& msg) {
        _console_write_out(msg, false);
        _console_flush_out();
        if (!::isatty(STDIN_FILENO)) {
            // Not a terminal (piped/scripted) — fall back to a normal read.
            ::std::string line;
            if (::std::getline(::std::cin, line)) {
                return line;
            }
            return ::std::nullopt;
        }
        ::termios oldt;
        ::tcgetattr(STDIN_FILENO, &oldt);
        ::termios newt = oldt;
        newt.c_lflag &= ~ECHO;                       // disable echo, keep line editing
        ::tcsetattr(STDIN_FILENO, TCSAFLUSH, &newt);
        ::std::string line;
        bool ok = (bool)::std::getline(::std::cin, line);
        ::tcsetattr(STDIN_FILENO, TCSAFLUSH, &oldt);  // restore echo
        _console_write_out("", true);                 // echo the newline the user typed
        if (ok) {
            return line;
        }
        return ::std::nullopt;
    }

bool Console::enableRawMode() {
    if (g_raw_active) {
        return true;
    }
    if (!::isatty(g_input_fd)) {
        return false;
    }
    if (::tcgetattr(g_input_fd, &g_orig_termios) != 0) {
        return false;
    }
        g_termios_saved = true;
        ::termios raw = g_orig_termios;
        raw.c_lflag &= ~(ECHO | ICANON | ISIG | IEXTEN);
        raw.c_iflag &= ~(IXON | ICRNL | BRKINT | INPCK | ISTRIP);
        raw.c_cflag |= CS8;
        raw.c_cc[VMIN]  = 1;   // block until at least 1 byte
        raw.c_cc[VTIME] = 0;
        if (::tcsetattr(g_input_fd, TCSAFLUSH, &raw) != 0) {
            return false;
        }
        g_raw_termios = raw;   // TERM-7: kept so a SIGCONT resume can re-apply raw mode
        g_raw_active = true;
        if (!g_atexit_registered) { ::atexit(restore_termios_atexit); g_atexit_registered = true; }
        _yeet_terminal_touched(g_input_fd);
        return true;
    }

void Console::disableRawMode() {
        if (g_raw_active && g_termios_saved) {
            ::tcsetattr(g_input_fd, TCSAFLUSH, &g_orig_termios);
            g_raw_active = false;
        }
    }

// ── TERM-4: the single key decoder ──────────────────────────────────────────────
// A faithful port of the agreed reference rule (keysurvey/models.py proposed(final=True),
// derived from a 22-terminal survey of 1,963 key definitions). readKey, readKeyTimeout and
// [ConsoleInputStream decodeKeys:] all decode through decodeKeyBytes, so there is exactly
// one decoder and no second parser to drift (the kavik bug class, TERM-4). Pure: no I/O.
namespace {
    int g_escape_delay_ms = 50;                 // ESCDELAY: inter-byte wait to end a sequence
    ::std::vector<::std::string> g_key_queue;    // tokens decoded from one burst, not yet returned
    ::std::size_t g_key_queue_pos = 0;

    // TERM-5: the detail behind the last PASTE / MOUSE token, and which opt-in input modes are on
    // (so _yeet_restore_terminal disables exactly those). The decoder fills a TermDecodeSink; the
    // interactive path copies it into these, the pure decodeKeyBytes passes no sink.
    ::std::string            g_last_paste;
    ::Yeet::Core::MouseEvent g_last_mouse;
    struct TermDecodeSink { ::std::string paste; ::Yeet::Core::MouseEvent mouse; bool have_paste = false; bool have_mouse = false; };

    bool key_queue_pop(::std::string& out) {
        if (g_key_queue_pos < g_key_queue.size()) {
            out = g_key_queue[g_key_queue_pos++];
            if (g_key_queue_pos >= g_key_queue.size()) { g_key_queue.clear(); g_key_queue_pos = 0; }
            return true;
        }
        return false;
    }

    // CSI "~"-final and rxvt ^ $ @ codes, plus VT220 F13–F20 (the final rule's TILDE ∪ TILDE_HI).
    const char* term4_tilde(int p) {
        switch (p) {
            case 1: return "HOME";  case 2: return "INSERT"; case 3: return "DELETE"; case 4: return "END";
            case 5: return "PGUP";  case 6: return "PGDN";   case 7: return "HOME";   case 8: return "END";
            case 11: return "F1"; case 12: return "F2"; case 13: return "F3"; case 14: return "F4"; case 15: return "F5";
            case 17: return "F6"; case 18: return "F7"; case 19: return "F8"; case 20: return "F9"; case 21: return "F10";
            case 23: return "F11"; case 24: return "F12";
            case 25: return "F13"; case 26: return "F14"; case 28: return "F15"; case 29: return "F16";
            case 31: return "F17"; case 32: return "F18"; case 33: return "F19"; case 34: return "F20";
            default: return nullptr;
        }
    }
    // CSI/SS3 letter finals (and A–D used by the rxvt lower-case forms).
    const char* term4_letter(char f) {
        switch (f) {
            case 'A': return "UP"; case 'B': return "DOWN"; case 'C': return "RIGHT"; case 'D': return "LEFT";
            case 'H': return "HOME"; case 'F': return "END"; case 'Z': return "BACKTAB";
            case 'P': return "F1"; case 'Q': return "F2"; case 'R': return "F3"; case 'S': return "F4";
            default: return nullptr;
        }
    }
    // modname(m): the xterm modifier number (m-1 is a bitmask: 1 Shift, 2 Alt, 4 Ctrl, 8 Meta→Alt).
    ::std::string term4_modname(int m) {
        int k = m - 1;
        ::std::string s;
        if (k & 4) {
            s += "CTRL";
        }
        if ((k & 2) || (k & 8)) {
            if (!s.empty()) {
                s += "_";
            }
            s += "ALT";
        }
        if (k & 1) {
            if (!s.empty()) {
                s += "_";
            }
            s += "SHIFT";
        }
        return s;
    }
    ::std::string term4_withmod(const ::std::string& base, int m) {
        ::std::string p = (m && m > 1) ? term4_modname(m) : ::std::string();
        return p.empty() ? base : (p + "_" + base);
    }
    // Add ALT to an already-decoded token, in CTRL_ALT_SHIFT order (the ESC-prefix Alt case).
    ::std::string term4_addalt(const ::std::string& k) {
        ::std::vector<::std::string> parts; ::std::string cur;
        for (char c : k) { if (c == '_') { parts.push_back(cur); cur.clear();
            } else {
                cur += c;
            }
        }
        parts.push_back(cur);
        ::std::string key = parts.back();
        auto in_mods = [&](const char* x) {
            if (::std::string(x) == "ALT") {
                return true; // ALT is being added
            }
            for (::std::size_t i = 0; i + 1 < parts.size(); ++i) {
                if (parts[i] == x) {
                    return true;
                }
            }
            return false;
        };
        ::std::string s;
        for (const char* x : {"CTRL", "ALT", "SHIFT"}) {
            if (in_mods(x)) {
                s += x;
                s += "_";
            }
        }
        return s + key;
    }
    // Parse ';'-separated decimal params from b[a,e); a non-digit field is 0 (matches the reference).
    ::std::vector<int> term4_params(const unsigned char* b, ::std::size_t a, ::std::size_t e) {
        ::std::vector<int> out;
        if (e <= a) {
            return out;
        }
        ::std::string cur;
        auto flush = [&] {
            long v = 0; bool dig = !cur.empty();
            for (char c : cur) { if (c < '0' || c > '9') { dig = false; break; } v = v * 10 + (c - '0');
                if (v > 1000000000) {
                    v = 1000000000;
                }
            }
            out.push_back(dig ? (int)v : 0); cur.clear();
        };
        for (::std::size_t i = a; i < e; ++i) { char c = (char)b[i];
            if (c == ';') {
                flush();
            } else {
                cur += c;
            }
        }
        flush();
        return out;
    }
    bool tok_has_alt(const ::std::string& k) {
        ::std::string cur;
        for (char c : k) { if (c == '_') {
                if (cur == "ALT") {
                    return true;
                }
                cur.clear();
            } else {
                cur += c;
            }
        }
        return cur == "ALT";
    }
    void term4_decode_into(const unsigned char* b, ::std::size_t n, ::std::vector<::std::string>& out, TermDecodeSink* sink = nullptr) {
        ::std::size_t i = 0;
        while (i < n) {
            unsigned char c = b[i];
            if (c != 27) {
                if (c == 13 || c == 10) {
                    out.push_back("ENTER");
                } else if (c == 9) {
                    out.push_back("TAB");
                } else if (c == 127 || c == 8) {
                    out.push_back("BACKSPACE");
                } else if (c >= 32 && c < 127) {
                    out.push_back(::std::string(1, (char)c));
                } else if (c < 32) {
                    out.push_back(::std::string("CTRL_") + (char)(c + 64));
                } else {
                    out.push_back("BYTE");
                }
                i += 1; continue;
            }
            if (i + 1 >= n) { out.push_back("ESC"); i += 1; continue; }
            unsigned char c1 = b[i+1];
            // ESC + a whole sequence = Alt + that key (iTerm2; xterm metaSendsEscape).
            if (c1 == 27 && i + 2 < n && (b[i+2] == '[' || b[i+2] == 'O')) {
                ::std::vector<::std::string> sub;
                term4_decode_into(b + i + 1, n - (i + 1), sub, sink);
                if (!sub.empty()) {
                    const ::std::string& k = sub[0];
                    out.push_back((k == "UNKNOWN" || tok_has_alt(k)) ? k : term4_addalt(k));
                    for (::std::size_t x = 1; x < sub.size(); ++x) {
                        out.push_back(sub[x]);
                    }
                }
                return;
            }
            // SS3 with parameters: ESC O <params> <final>  (konsole/old VTE Shift+F1, etc.)
            if (c1 == 'O' && i + 2 < n && b[i+2] >= 0x30 && b[i+2] <= 0x3F) {
                ::std::size_t j = i + 2;
                while (j < n && b[j] >= 0x30 && b[j] <= 0x3F) {
                    j++;
                }
                if (j >= n) { out.push_back("UNKNOWN"); i = n; continue; }
                ::std::vector<int> ps = term4_params(b, i + 2, j);
                int m = ps.empty() ? 1 : ps.back();
                const char* base = term4_letter((char)b[j]);
                out.push_back(base ? term4_withmod(base, m) : "UNKNOWN");
                i = j + 1; continue;
            }
            // SS3 plain: ESC O <f>
            if (c1 == 'O' && i + 2 < n) {
                char f = (char)b[i+2];
                if (f >= 'a' && f <= 'd') { out.push_back(::std::string("CTRL_") + term4_letter((char)(f - 32))); i += 3; continue; }
                const char* base = term4_letter(f);
                out.push_back(base ? base : "UNKNOWN"); i += 3; continue;
            }
            // CSI: ESC [ ...
            if (c1 == '[') {
                ::std::size_t j = i + 2;
                // TERM-5: SGR mouse  ESC [ < Cb ; Cx ; Cy (M | m)  — M a press/drag, m a release.
                if (j < n && b[j] == '<') {
                    ::std::size_t p = j + 1;
                    while (p < n && ((b[p] >= '0' && b[p] <= '9') || b[p] == ';')) {
                        p++;
                    }
                    if (p >= n || (b[p] != 'M' && b[p] != 'm')) { out.push_back("UNKNOWN"); i = (p >= n) ? n : (p + 1); continue; }
                    ::std::vector<int> mp = term4_params(b, j + 1, p);
                    char mfin = (char)b[p];
                    int cb = mp.size() > 0 ? mp[0] : 0;
                    MouseEvent ev;
                    ev.x = mp.size() > 1 ? mp[1] : 0;
                    ev.y = mp.size() > 2 ? mp[2] : 0;
                    ev.shift = (cb & 4) != 0; ev.alt = (cb & 8) != 0; ev.ctrl = (cb & 16) != 0;
                    if (cb & 64)      { ev.kind = "wheel"; ev.button = (cb & 1) ? 5 : 4; }
                    else if (cb & 32) { ev.kind = "drag";  ev.button = cb & 3; }
                    else              { ev.kind = (mfin == 'M') ? "press" : "release"; ev.button = cb & 3; }
                    out.push_back("MOUSE");
                    if (sink) { sink->mouse = ev; sink->have_mouse = true; }
                    i = p + 1; continue;
                }
                // Linux console F1–F5: ESC [ [ A..E
                if (j < n && b[j] == '[' && j + 1 < n) {
                    char g = (char)b[j+1];
                    const char* t = (g=='A')?"F1":(g=='B')?"F2":(g=='C')?"F3":(g=='D')?"F4":(g=='E')?"F5":"UNKNOWN";
                    out.push_back(t); i = j + 2; continue;
                }
                ::std::size_t ps = j;
                while (j < n && b[j] >= 0x30 && b[j] <= 0x3F) {
                    j++;
                }
                ::std::size_t pe = j;
                while (j < n && b[j] >= 0x20 && b[j] <= 0x2F) {
                    if (b[j] == '$') {
                        break; // rxvt: '$' is a final (Shift), not an intermediate
                    }
                    j++;
                }
                if (j >= n) { out.push_back("UNKNOWN"); i = n; continue; }
                char fin = (char)b[j];
                ::std::vector<int> params = (pe > ps) ? term4_params(b, ps, pe) : ::std::vector<int>{};
                int p0 = params.empty() ? 0 : params[0];
                int m  = params.size() > 1 ? params[1] : 1;
                if ((fin == '^' || fin == '$' || fin == '@') && term4_tilde(p0)) {
                    const char* pre = (fin == '^') ? "CTRL_" : (fin == '$') ? "SHIFT_" : "CTRL_SHIFT_";
                    out.push_back(::std::string(pre) + term4_tilde(p0)); i = j + 1; continue;
                }
                if ((fin >= 'a' && fin <= 'd') && params.empty()) {
                    out.push_back(::std::string("SHIFT_") + term4_letter((char)(fin - 32))); i = j + 1; continue;
                }
                if (fin == '~') {
                    if (p0 == 200) {
                        // TERM-5 bracketed paste: capture everything up to ESC [ 2 0 1 ~ as one PASTE.
                        ::std::size_t s = j + 1, endpos = n;
                        for (::std::size_t k = s; k + 6 <= n; ++k) {
                            if (b[k]==27 && b[k+1]=='[' && b[k+2]=='2' && b[k+3]=='0' && b[k+4]=='1' && b[k+5]=='~') { endpos = k; break;
                            }
                        }
                        out.push_back("PASTE");
                        if (sink) { sink->paste.assign(reinterpret_cast<const char*>(b + s), endpos - s); sink->have_paste = true; }
                        i = (endpos == n) ? n : (endpos + 6); continue;
                    }
                    if (p0 == 201) { i = j + 1; continue; }   // a stray paste-end marker: ignore it
                    const char* base = term4_tilde(p0);
                    out.push_back(base ? term4_withmod(base, m) : "UNKNOWN");
                } else if (fin == 'I' && params.empty()) {
                    out.push_back("FOCUS_IN");             // TERM-5 focus reporting (?1004)
                } else if (fin == 'O' && params.empty()) {
                    out.push_back("FOCUS_OUT");
                } else {
                    const char* base = term4_letter(fin);
                    out.push_back(base ? term4_withmod(base, m) : "UNKNOWN");
                }
                i = j + 1; continue;
            }
            // ESC + printable = ALT_<char>
            if (c1 >= 32 && c1 < 127) { out.push_back(::std::string("ALT_") + (char)c1); i += 2; continue; }
            // ESC + anything else
            out.push_back("ESC"); i += 1;
        }
    }

    // Collect one key's worth of bytes from fd 0 (first byte c0 already read) and fill the
    // token queue. An ESC burst is gathered within the escape delay and decoded; a UTF-8
    // lead gathers its continuation bytes and is returned as the character itself (the
    // decoder treats a high byte as opaque — readKey yields typed text, decodeKeys: does not).
    void key_collect_and_queue(int c0) {
        g_key_queue.clear(); g_key_queue_pos = 0;
        ::std::vector<unsigned char> buf;
        buf.push_back((unsigned char)c0);
        if (c0 == 0x1b) {
            while (input_ready(g_escape_delay_ms)) { int cc = read_byte();
                if (cc < 0) {
                    break;
                }
                buf.push_back((unsigned char)cc);
            }
        } else if (c0 >= 0x80) {
            int extra = ((c0 & 0xE0) == 0xC0) ? 1 : ((c0 & 0xF0) == 0xE0) ? 2 : ((c0 & 0xF8) == 0xF0) ? 3 : 0;
            for (int k = 0; k < extra; ++k) {
                if (!input_ready(g_escape_delay_ms)) {
                    break;
                }
                int cc = read_byte();
                if (cc < 0) {
                    break;
                }
                buf.push_back((unsigned char)cc);
            }
            g_key_queue.push_back(::std::string(buf.begin(), buf.end()));
            return;
        }
        // TERM-5: decode with a sink so a PASTE/MOUSE in this burst records its detail for
        // pastedText / lastMouse (the pure decodeKeyBytes used by decodeKeys: takes no sink).
        TermDecodeSink sink;
        ::std::vector<::std::string> toks;
        term4_decode_into(buf.data(), buf.size(), toks, &sink);
        if (sink.have_paste) {
            g_last_paste = sink.paste;
        }
        if (sink.have_mouse) {
            g_last_mouse = sink.mouse;
        }
        toks.swap(g_key_queue);
    }
}

::std::vector<::std::string> Console::decodeKeyBytes(const unsigned char* b, ::std::size_t n) {
    ::std::vector<::std::string> out;
    term4_decode_into(b, n, out);
    return out;
}

void Console::setEscapeDelay(int64_t ms) {
    g_escape_delay_ms = (ms < 0) ? 0 : (ms > 60000 ? 60000 : (int)ms);
}

// TERM-5: turn an opt-in input mode on/off. Written to stdout (flushed first so it doesn't
// interleave with buffered output); enabling marks the mode so _yeet_restore_terminal disables
// it, and marks stdout touched so the restore reaches it.
namespace {
    void _term_input_mode(const ::std::string& seq, unsigned bit, bool on) {
        _console_flush_out();
        write_all_fd_(STDOUT_FILENO, seq.data(), seq.size());
        if (on) { g_input_modes |= bit; _yeet_terminal_touched(STDOUT_FILENO); }
        else    { g_input_modes &= ~bit; }
    }
}
void Console::enableBracketedPaste()  { _term_input_mode("\x1b[?2004h", 1, true);  }
void Console::disableBracketedPaste() { _term_input_mode("\x1b[?2004l", 1, false); }
void Console::enableMouse()           { _term_input_mode("\x1b[?1000h\x1b[?1002h\x1b[?1006h", 2, true);  }
void Console::disableMouse()          { _term_input_mode("\x1b[?1000l\x1b[?1002l\x1b[?1006l", 2, false); }
void Console::enableFocusEvents()     { _term_input_mode("\x1b[?1004h", 4, true);  }
void Console::disableFocusEvents()    { _term_input_mode("\x1b[?1004l", 4, false); }
::std::string            Console::pastedText() { return g_last_paste; }
::Yeet::Core::MouseEvent Console::lastMouse()  { return g_last_mouse; }

// TERM-9: streams on the controlling terminal (/dev/tty), for a program whose stdio is redirected.
::std::shared_ptr<ConsoleStream> ConsoleStream::terminal_output_stream() {
    static ::std::shared_ptr<ConsoleStream> s = []() -> ::std::shared_ptr<ConsoleStream> {
        ::FILE* f = ::fopen("/dev/tty", "w");
        if (!f) {
            throw ::Yeet::Core::HandleClosedException("terminal (/dev/tty)");
        }
        return ::std::make_shared<ConsoleStream>(f);
    }();
    return s;
}
::std::shared_ptr<ConsoleInputStream> ConsoleInputStream::terminal_input_stream() {
    // Point the interactive key path at /dev/tty (once). Line reads and readPassword still use
    // std::cin — this routes the raw/readKey path, which is what a picker in a pipeline needs.
    if (g_input_fd == STDIN_FILENO) {
        int fd = ::open("/dev/tty", O_RDWR | O_NOCTTY);
        if (fd < 0) {
            throw ::Yeet::Core::HandleClosedException("terminal (/dev/tty)");
        }
        g_input_fd = fd;
    }
    return stdin_stream();
}

::std::string Console::readKey() {
        ::std::string tok;
        if (key_queue_pop(tok)) {
            return tok; // drain a multi-key burst one token per call
        }
        if (!g_raw_active) {
            if (!enableRawMode()) {                   // not a TTY — degrade to line read
                _stdin_wait_via_lane();
                ::std::string line;
                if (::std::getline(::std::cin, line)) {
                    return line;
                }
                return "EOF";
            }
        }
        // serve the lane until a key; TERM-6: also watch the signal self-pipe so a
        // resize or resume yields one RESIZE token instead of being swallowed.
        int ev = _term_wait_key_event(-1);
        if (ev == 2) {
            return "RESIZE";
        }
        if (ev < 0) {
            return "EOF";
        }
        int c = read_byte();
        if (c < 0) {
            return "EOF";
        }
        key_collect_and_queue(c);
        if (key_queue_pop(tok)) {
            return tok;
        }
        return "";                                    // an empty burst (should not happen)
    }

::std::string Console::readKeyTimeout(int64_t ms) {
        ::std::string tok;
        if (key_queue_pop(tok)) {
            return tok;
        }
        if (!g_raw_active) {
            if (!enableRawMode()) {                   // not a TTY — degrade to a line read
                int wait_ms = (ms > 2000000000) ? 2000000000 : (int)ms;
                if (ms >= 0) {
                    if (!input_ready(wait_ms)) {
                        return "NONE";
                    }
                } else {
                    _stdin_wait_via_lane();
                }
                ::std::string line;
                if (::std::getline(::std::cin, line)) {
                    return line;
                }
                return "EOF";
            }
        }
        // TERM-6: one cooperative wait on stdin + the signal self-pipe. ms < 0 waits indefinitely
        // (serving the lane, like readKey); otherwise it is the bounded pump step (§6.4).
        int ev = _term_wait_key_event(ms);
        if (ev == 2) {
            return "RESIZE";
        }
        if (ev == 0) {
            return "NONE";
        }
        if (ev < 0) {
            return "EOF";
        }
        int c = read_byte();
        if (c < 0) {
            return "EOF";
        }
        key_collect_and_queue(c);
        if (key_queue_pop(tok)) {
            return tok;
        }
        return "NONE";
    }

// TERM-7: suspend like a shell's Ctrl-Z (see the header). Restores the terminal via the SIGTSTP
// handler, stops, and re-applies raw mode + the alternate screen on resume.
bool Console::suspend() {
    if (!::isatty(g_input_fd)) {
        return false;
    }
        _yeet_terminal_touched(g_input_fd);       // ensure the handlers + self-pipe are armed
        ::raise(SIGTSTP);                          // handler restores, then re-raises the default → stop
        // On a normal interactive session the SIGCONT handler already armed the resume + re-installed
        // the TSTP handler. But a stop sent to an orphaned process group is DISCARDED by the kernel,
        // in which case the TSTP handler still ran (restoring cooked mode and resetting its own
        // disposition) but no stop/resume happened. Re-arm unconditionally so suspend always returns
        // with raw mode + the alternate screen restored and one RESIZE owed; re-install our TSTP
        // handler only if nothing else now owns it.
        struct sigaction cur{};
        if (::sigaction(SIGTSTP, nullptr, &cur) == 0 && cur.sa_handler == SIG_DFL) {
            _term_reinstall_tstp();
        }
        g_resume_pending.store(1, ::std::memory_order_release);
        g_resize_pending.store(1, ::std::memory_order_release);
        _term_handle_resume();                     // re-apply raw mode + alternate screen(s)
        return true;
    }

// TERM-4: the [ConsoleInputStream decodeKeys:] class method — decode a Bytes buffer into key
// tokens through the one decoder. Defined out of line because Bytes is declared after the handle.
::std::vector<::std::string> ConsoleInputStream::decodeKeys(const ::Yeet::Core::Bytes& bytes) {
    return Console::decodeKeyBytes(bytes._buf.data(), bytes._buf.size());
}

// HL-1: one raw byte from fd 0, waiting indefinitely THROUGH the calling lane so the lane
// keeps serving other calls instead of being parked on a blocking select — the same
// cooperative wait readKey uses. Returns 0..255, or -2 on EOF/error. Honours raw mode and
// never buffers ahead (reads fd 0 directly, like readByteTimeout:'s bounded path).
int64_t Console::readByteBlockingViaLane() {
        for (;;) {
            ::Yeet::Core::rt::yeet_blocking_wait(g_input_fd, POLLIN, -1);
            unsigned char b;
            ssize_t n = ::read(g_input_fd, &b, 1);
            if (n == 1) {
                return static_cast<int64_t>(b);
            }
            if (n == 0) {
                return -2; // EOF
            }
            if (errno == EINTR) {
                continue; // e.g. a signal interrupted the read — retry
            }
            return -2;                          // read error
        }
    }

// TERM-1: query the controlling terminal's size via TIOCGWINSZ on stdout.
// Returns 0 when stdout is not a TTY or the kernel reports an unknown size.
int64_t Console::terminalWidth() {
        struct winsize ws{};
        if (::ioctl(STDOUT_FILENO, TIOCGWINSZ, &ws) == 0 && ws.ws_col > 0) {
            return static_cast<int64_t>(ws.ws_col);
        }
        return 0;
    }

int64_t Console::terminalHeight() {
        struct winsize ws{};
        if (::ioctl(STDOUT_FILENO, TIOCGWINSZ, &ws) == 0 && ws.ws_row > 0) {
            return static_cast<int64_t>(ws.ws_row);
        }
        return 0;
    }

// TERM-2: the alternate screen, per stream (see the header). The fds that
// entered it are remembered so the crash handlers and exit can restore every one of
// them with constant, signal-safe writes.
namespace {
    int  g_alt_fds[8];
    int  g_alt_count = 0;
    void write_all_fd(int fd, const char* p, size_t n) {
        while (n > 0) {
            ssize_t w = ::write(fd, p, n);
            if (w <= 0) {
                return;
            }
            p += w; n -= (size_t)w;
        }
    }
    int64_t winsize_of(int fd, bool cols) {
        struct winsize ws{};
        if (::ioctl(fd, TIOCGWINSZ, &ws) != 0) {
            return 0;
        }
        return cols ? (ws.ws_col > 0 ? (int64_t)ws.ws_col : 0) : (ws.ws_row > 0 ? (int64_t)ws.ws_row : 0);
    }
}

void _yeet_leave_alternate_screens() noexcept {
    static const char seq[] = "\x1b[?25h\x1b[?1049l";
    for (int i = 0; i < g_alt_count; ++i) {
        write_all_fd(g_alt_fds[i], seq, sizeof(seq) - 1);
    }
    g_alt_count = 0;
}

// TERM-7: restore the terminal for a shell the way _yeet_restore_terminal does, but WITHOUT
// clearing the alt-fd list or the raw flag — a stop is temporary, and resume re-applies both.
// Signal-safe: constant writes and tcsetattr only.
void _yeet_suspend_terminal() noexcept {
    static const char leave[] = "\x1b[?25h\x1b[?1049l";
    for (int i = 0; i < g_alt_count; ++i) {
        write_all_fd(g_alt_fds[i], leave, sizeof(leave) - 1);
    }
    static const char sane[] = "\x1b[0m\x1b[?25h";
    for (int i = 0; i < g_touched_count; ++i) {
        write_all_fd(g_touched_fds[i], sane, sizeof(sane) - 1);
    }
    if (g_raw_active && g_termios_saved) {
        ::tcsetattr(g_input_fd, TCSAFLUSH, &g_orig_termios);
    }
}

namespace {
    // TERM-7: re-apply raw mode and re-enter every alternate screen after a SIGCONT. Runs in
    // normal context (called from readKey / suspend, never a handler), so tcsetattr + writes are
    // safe. Leaves g_resize_pending set (the SIGCONT handler armed it) so the caller emits RESIZE.
    void _term_handle_resume() {
        if (!g_resume_pending.exchange(0, ::std::memory_order_acq_rel)) {
            return;
        }
        if (g_raw_active && g_termios_saved) {
            ::tcsetattr(g_input_fd, TCSAFLUSH, &g_raw_termios);
        }
        static const char enter[] = "\x1b[?1049h\x1b[?25l\x1b[H";
        for (int i = 0; i < g_alt_count; ++i) {
            write_all_fd(g_alt_fds[i], enter, sizeof(enter) - 1);
        }
    }

    // TERM-6: wait for a keypress or a terminal signal, serving the lane (yeet_blocking_wait2
    // watches stdin AND the self-pipe). Returns 1 = stdin readable, 0 = timed out, 2 = resize or
    // resume (emit one RESIZE token), -1 = error. timeout_ms < 0 waits indefinitely.
    int _term_wait_key_event(int64_t timeout_ms) {
        const bool timed = timeout_ms >= 0;
        const auto deadline = ::Yeet::Core::rt::yeet_deadline_after_ms(timed ? timeout_ms : 0);
        for (;;) {
            if (g_resume_pending.load(::std::memory_order_acquire)) {
                _term_handle_resume();
            }
            if (g_resize_pending.exchange(0, ::std::memory_order_acq_rel)) {
                return 2;
            }
            int64_t to = -1;
            if (timed) {
                auto left = ::std::chrono::ceil<::std::chrono::milliseconds>(deadline - ::std::chrono::steady_clock::now()).count();
                if (left <= 0) {
                    return 0;
                }
                to = left;
            }
            int r = ::Yeet::Core::rt::yeet_blocking_wait2(g_input_fd, POLLIN, g_sig_pipe[0], POLLIN, to);
            if (r < 0) {
                return -1;
            }
            if (r == 0) {
                return 0;
            }
            if (r & 2) {                                  // self-pipe nudged: drain, re-check flags
                char buf[64]; while (::read(g_sig_pipe[0], buf, sizeof buf) > 0) {}
                continue;
            }
            if (r & 1) {
                return 1; // stdin readable
            }
        }
    }
}

int64_t ConsoleStream::get_width()  const { return ::isatty(::fileno(_fp)) ? winsize_of(::fileno(_fp), true)  : 0; }
int64_t ConsoleStream::get_height() const { return ::isatty(::fileno(_fp)) ? winsize_of(::fileno(_fp), false) : 0; }

bool ConsoleStream::enterAlternateScreen() {
        ::std::lock_guard<::std::mutex> _g(_mtx);
        int fd = ::fileno(_fp);
        if (!::isatty(fd)) {
            return false;
        }
        if (_altScreen) {
            return true;
        }
        ::fflush(_fp);
        static const char seq[] = "\x1b[?1049h\x1b[?25l\x1b[H";
        write_all_fd(fd, seq, sizeof(seq) - 1);
        _altScreen = true;
        if (g_alt_count < 8) {
            g_alt_fds[g_alt_count++] = fd;
        }
        _yeet_terminal_touched(fd);
        return true;
    }

void ConsoleStream::leaveAlternateScreen() {
        ::std::lock_guard<::std::mutex> _g(_mtx);
        if (!_altScreen) {
            return;
        }
        int fd = ::fileno(_fp);
        ::fflush(_fp);
        static const char seq[] = "\x1b[?25h\x1b[?1049l";
        write_all_fd(fd, seq, sizeof(seq) - 1);
        _altScreen = false;
        for (int i = 0; i < g_alt_count; ++i) {
            if (g_alt_fds[i] == fd) { g_alt_fds[i] = g_alt_fds[--g_alt_count]; break;
            }
        }
    }

void ConsoleStream::drawFrame(const ::std::string& text) {
        ::std::lock_guard<::std::mutex> _g(_mtx);
        int fd = ::fileno(_fp);
        ::fflush(_fp);
        if (!_altScreen && !::isatty(fd)) { write_all_fd(fd, text.data(), text.size()); return; }
        ::std::string out;
        out.reserve(text.size() + text.size() / 16 + 16);
        out += "\x1b[H";
        size_t i = 0;
        while (i < text.size()) {
            size_t nl = text.find('\n', i);
            if (nl == ::std::string::npos) { out.append(text, i, ::std::string::npos); out += "\x1b[K"; break; }
            out.append(text, i, nl - i);
            out += "\x1b[K\n";
            i = nl + 1;
        }
        out += "\x1b[J";
        write_all_fd(fd, out.data(), out.size());
    }

// One engine PER THREAD. Yeet code runs on worker-pool threads (a Coordinator's units, a
// subscribeAsync: handler, an offload: body) as well as on the lanes, and std::mt19937_64 is
// not safe to share: a function-local `static` engine was a data race the moment two pool
// threads asked for a random number at once (found by TSan on the zombie demo's tick once its
// agents became Coordinator units). thread_local gives every thread its own engine,
// seeded from random_device on first use — no lock on the hot path, and the stream a single
// thread sees is as before.
static ::std::mt19937_64& yeet_random_engine() {
        static thread_local ::std::mt19937_64 gen(::std::random_device{}());
        return gen;
    }

int64_t Math::randomInt() {
        return static_cast<int64_t>(yeet_random_engine()());
    }

int64_t Math::randomIntFrom_to(int64_t from, int64_t to) {
        // uniform_int_distribution requires from <= to; violating it is
        // undefined behaviour. P2-14: a reversed range used to be silently swapped,
        // hiding a caller's bug (`randomIntFrom:10 to:0` is almost always a mistake).
        // It is now a catchable Exception.
        if (from > to) {
            throw Exception("Math.randomIntFrom:to: range is inverted (from " + ::std::to_string(from) + " > to " + ::std::to_string(to) + ")");
        }
        ::std::uniform_int_distribution<int64_t> dist(from, to);
        return dist(yeet_random_engine());
    }

double Math::randomFloat() {
        ::std::uniform_real_distribution<double> dist(0.0, 1.0);
        return dist(yeet_random_engine());
    }


// ---- Text (folded into Core; formerly yeet_stdlib_text.cpp) ----

::std::string Match::describe() const {
        ::std::string s = "Match { value: \"" + value + "\"";
        s += ", start: " + ::std::to_string(start);
        s += ", end: " + ::std::to_string(end);
        if (!groups.empty()) {
            s += ", groups: [";
            for (size_t i = 0; i < groups.size(); i++) {
                if (i > 0) {
                    s += ", ";
                }
                s += "\"" + groups[i] + "\"";
            }
            s += "]";
        }
        s += " }";
        return s;
    }

// ---- Bytes (Core's since imports step 3-8a) ----

int64_t Bytes::int64At(int64_t i) const {
        _checkRange(i, 8);
        int64_t v = 0;
        for (int k = 0; k < 8; ++k) {
            v |= (static_cast<int64_t>(_buf[(size_t)i + k]) << (8 * k));
        }
        return v;
    }

::std::string Bytes::cStringAt(int64_t i) const {
        // guard the start index like every other Bytes
        // accessor (which route through _checkRange). Without this, a negative i passed
        // the `i < size` test below and indexed _buf (an unchecked vector operator[])
        // out of bounds — a heap over-read reachable from [Bytes cStringAt:]. i == size
        // reads an empty C string at the very end; i > size is out of range.
        if (i < 0 || i > (int64_t)_buf.size()) {
            throw IndexOutOfBoundsException(i, (int64_t)_buf.size());
        }
        ::std::string r;
        while (i < (int64_t)_buf.size() && _buf[i] != 0) {
            r += (char)_buf[i++];
        }
        return r;
    }

Bytes Bytes::slice(int64_t start, int64_t n) const {
        // P2-14: a clamping slice silently returned short or empty data, hiding an
        // out-of-range index. Now it validates like `Array slice:` and `String substring:`
        // and raises a catchable Exception. (It was already memory-safe; this is about
        // surfacing the bug, not safety.)
        int64_t sz = static_cast<int64_t>(_buf.size());
        if (start < 0 || start > sz) {
            throw Exception("Bytes.slice: start " + ::std::to_string(start) + " out of bounds (count=" + ::std::to_string(sz) + ")");
        }
        if (n < 0 || start > sz - n) {
            throw Exception("Bytes.slice: length " + ::std::to_string(n) + " exceeds available bytes from index " + ::std::to_string(start) + " (count=" + ::std::to_string(sz) + ")");
        }
        Bytes b;
        b._buf.assign(_buf.begin() + start, _buf.begin() + start + n);
        return b;
    }

void Bytes::appendLenenc(int64_t v) {
        if (v < 251) { _buf.push_back((uint8_t)v); }
        else if (v < 65536) { _buf.push_back(0xFC); appendInt16(v); }
        else if (v < 16777216) { _buf.push_back(0xFD); appendInt24(v); }
        else { _buf.push_back(0xFE); appendInt32((int64_t)(v & 0xFFFFFFFF)); appendInt32((int64_t)(v >> 32)); }
    }

Bytes Bytes::xorWith(const Bytes& other) const {
        Bytes r;
        size_t n = ::std::min(_buf.size(), other._buf.size());
        r._buf.resize(n);
        for (size_t k = 0; k < n; ++k) {
            r._buf[k] = _buf[k] ^ other._buf[k];
        }
        return r;
    }

// ---- Encodings: Base64 / Base32 / Hex (RFC 4648), pure byte<->string --------
::std::string Bytes::base64() const {
    static const char* chars = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    ::std::string out;
    // Unsigned accumulator, and the consumed high bits are masked off every step,
    // so `buf` stays within ~14 bits — no signed overflow, no reliance on wrap.
    unsigned int buf = 0; int bits = 0;
    for (uint8_t c : _buf) {
        buf = (buf << 8) | c; bits += 8;
        while (bits >= 6) { bits -= 6; out += chars[(buf >> bits) & 0x3f]; }
        buf &= (bits > 0) ? ((1u << bits) - 1u) : 0u;
    }
    if (bits > 0) {
        out += chars[(buf << (6 - bits)) & 0x3f];
    }
    while (out.size() % 4) {
        out += '=';
    }
    return out;
}

Bytes Bytes::fromBase64(const ::std::string& s) {
    static const int L[256] = {
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1, -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,62,-1,-1,-1,63, 52,53,54,55,56,57,58,59,60,61,-1,-1,-1,-1,-1,-1,
        -1, 0, 1, 2, 3, 4, 5, 6, 7, 8, 9,10,11,12,13,14, 15,16,17,18,19,20,21,22,23,24,25,-1,-1,-1,-1,-1,
        -1,26,27,28,29,30,31,32,33,34,35,36,37,38,39,40, 41,42,43,44,45,46,47,48,49,50,51,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1, -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1, -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1, -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1, -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1
    };
    // Decoding stopped at the first '=' and returned what it had:
    // "QUJD=junk" was ABC, and of two blocks joined together ("QQ==QUJD") only the first
    // came back. A length no encoder produces ("Q": six bits, no byte) was an empty
    // result, and spare bits were ignored, so "QQ==" and "QR==" both decoded to "A" —
    // two spellings of one value, which matters wherever encoded text is compared or
    // signed. RFC 4648 lets a decoder refuse all of these; this one now does. Padding
    // may still be left off entirely.
    Bytes out;
    unsigned int buf = 0; int bits = 0;
    size_t digits = 0, pad = 0;
    for (unsigned char c : s) {
        if (c == '=') { pad++; continue; }
        if (pad) {
            throw Exception("Bytes.fromBase64: data after the '=' padding");
        }
        int d = L[c];
        if (d == -1) {
            throw Exception("Bytes.fromBase64: invalid base64 character");
        }
        digits++;
        buf = (buf << 6) | (unsigned)d; bits += 6;
        if (bits >= 8) { bits -= 8; out._buf.push_back((uint8_t)((buf >> bits) & 0xff)); }
        buf &= (bits > 0) ? ((1u << bits) - 1u) : 0u;
    }
    if (digits % 4 == 1) {
        throw Exception("Bytes.fromBase64: the input is cut short (a lone final character holds no whole byte)");
    }
    if (pad && (digits + pad) % 4 != 0) {
        throw Exception("Bytes.fromBase64: wrong amount of '=' padding");
    }
    if (pad > 2) {
        throw Exception("Bytes.fromBase64: wrong amount of '=' padding");
    }
    if (buf != 0) {
        throw Exception("Bytes.fromBase64: the final character has bits set that belong to no byte (not a canonical encoding)");
    }
    return out;
}

::std::string Bytes::base32() const {
    static const char* chars = "ABCDEFGHIJKLMNOPQRSTUVWXYZ234567";
    ::std::string out;
    unsigned int buf = 0; int bits = 0;
    for (uint8_t c : _buf) {
        buf = (buf << 8) | c; bits += 8;
        while (bits >= 5) { bits -= 5; out += chars[(buf >> bits) & 0x1f]; }
        buf &= (bits > 0) ? ((1u << bits) - 1u) : 0u;
    }
    if (bits > 0) {
        out += chars[(buf << (5 - bits)) & 0x1f];
    }
    while (out.size() % 8) {
        out += '=';
    }
    return out;
}

Bytes Bytes::fromBase32(const ::std::string& s) {
    auto dec = [](unsigned char c) -> int {
        if (c >= 'A' && c <= 'Z') {
            return c - 'A';
        }
        if (c >= 'a' && c <= 'z') {
            return c - 'a'; // accept lowercase
        }
        if (c >= '2' && c <= '7') {
            return c - '2' + 26;
        }
        return -1;
    };
    // K-4, as for base64: nothing after the padding, no impossible length, no spare bits.
    // White space is still skipped (base32 keys are often written in groups).
    Bytes out;
    unsigned int buf = 0; int bits = 0;
    size_t digits = 0, pad = 0;
    for (unsigned char c : s) {
        if (c == ' ' || c == '\n' || c == '\r' || c == '\t') {
            continue; // skip whitespace
        }
        if (c == '=') { pad++; continue; }
        if (pad) {
            throw Exception("Bytes.fromBase32: data after the '=' padding");
        }
        int d = dec(c);
        if (d == -1) {
            throw Exception("Bytes.fromBase32: invalid base32 character");
        }
        digits++;
        buf = (buf << 5) | (unsigned)d; bits += 5;
        if (bits >= 8) { bits -= 8; out._buf.push_back((uint8_t)((buf >> bits) & 0xff)); }
        buf &= (bits > 0) ? ((1u << bits) - 1u) : 0u;
    }
    const size_t tail = digits % 8;   // a final group holds 2, 4, 5 or 7 characters (1, 2, 3 or 4 bytes)
    if (tail == 1 || tail == 3 || tail == 6) {
        throw Exception("Bytes.fromBase32: the input is cut short (its last group holds no whole byte)");
    }
    if (pad && (digits + pad) % 8 != 0) {
        throw Exception("Bytes.fromBase32: wrong amount of '=' padding");
    }
    if (buf != 0) {
        throw Exception("Bytes.fromBase32: the final character has bits set that belong to no byte (not a canonical encoding)");
    }
    return out;
}

::std::string Bytes::hex() const {
    static const char* d = "0123456789abcdef";
    ::std::string out;
    out.reserve(_buf.size() * 2);
    for (uint8_t c : _buf) { out += d[c >> 4]; out += d[c & 0x0f]; }
    return out;
}

Bytes Bytes::fromHex(const ::std::string& s) {
    auto v = [](unsigned char c) -> int {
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
    };
    if (s.size() % 2) {
        throw Exception("Bytes.fromHex: odd-length hex string");
    }
    Bytes out;
    out._buf.reserve(s.size() / 2);
    for (size_t i = 0; i < s.size(); i += 2) {
        int hi = v((unsigned char)s[i]), lo = v((unsigned char)s[i + 1]);
        if (hi == -1 || lo == -1) {
            throw Exception("Bytes.fromHex: invalid hex digit");
        }
        out._buf.push_back((uint8_t)((hi << 4) | lo));
    }
    return out;
}

::std::string MatchResult::describe() const {
        ::std::string s = "MatchResult { count: " + ::std::to_string(count);
        s += ", isMatch: ";
        s += (isMatch ? "true" : "false");
        s += ", matches: [";
        for (size_t i = 0; i < matches.size(); i++) {
            if (i > 0) {
                s += ", ";
            }
            s += matches[i].describe();
        }
        s += "] }";
        return s;
    }

}  // namespace Yeet::Core
