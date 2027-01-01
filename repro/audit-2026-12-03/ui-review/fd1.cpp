// The file dialog on directories a careful user would not have.
#include "yeet_graphics_ui_headless.h"
#include <chrono>
#include <fcntl.h>
#include <random>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
using namespace Yeet::Graphics::UI;
static long ms(std::chrono::steady_clock::time_point t0) { return (long)std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count(); }
static void child(const char* what, std::function<std::string()> f, int secs = 60) {
    fflush(stdout); pid_t pid = fork();
    if (pid == 0) { alarm(secs); std::string r; try { r = f(); } catch (const Yeet::Core::Exception& e) { r = std::string("raises: ") + e.what(); }
        catch (const std::exception& e) { r = std::string("NATIVE C++ exception: ") + e.what(); }
        printf("   %-58s -> %s\n", what, r.substr(0, 160).c_str()); fflush(stdout); _exit(0); }
    int st; waitpid(pid, &st, 0);
    if (WIFSIGNALED(st)) printf("   %-58s -> %s\n", what, WTERMSIG(st) == SIGALRM ? "HANGS (stopped by the probe)" : strsignal(WTERMSIG(st)));
}
int main(int argc, char** argv) {
    std::string base = "/tmp/_fd1_probe"; system(("rm -rf " + base).c_str()); mkdir(base.c_str(), 0755);
    auto touch = [&](const std::string& d, const std::string& n) { int fd = open((d + "/" + n).c_str(), O_CREAT | O_WRONLY, 0644); if (fd >= 0) close(fd); return fd >= 0; };
    printf("== listing\n");
    for (int n : {2000, 50000}) { std::string d = base + "/many" + std::to_string(n); mkdir(d.c_str(), 0755); for (int i = 0; i < n; ++i) touch(d, "file" + std::to_string(i) + ".txt");
        child(("open the dialog on a directory of " + std::to_string(n) + " files").c_str(), [&] { FileDialog fd; auto t0 = std::chrono::steady_clock::now(); fd.show(FileDialog::OPEN, d, ""); long open_ms = ms(t0);
            auto w = Window::create("", 800, 600); auto ov = FileDialogOverlay::makeOpen(std::make_shared<EventHandler>([](UIEvent){}), "", d); w->attachOverlay(ov); w->run();
            t0 = std::chrono::steady_clock::now(); for (int i = 0; i < 5; ++i) { w->_bg_dirty = true; w->run(); } return std::to_string(fd._entries.size()) + " entries listed in " + std::to_string(open_ms) + " ms; a frame takes " + std::to_string(ms(t0) / 5) + " ms"; }); }
    { std::string d = base + "/odd"; mkdir(d.c_str(), 0755); touch(d, std::string(255, 'n')); touch(d, "new\nline"); touch(d, "caf\xc3\xa9.txt"); touch(d, "bad\xff\xfename"); touch(d, "tab\there"); mkfifo((d + "/fifo").c_str(), 0644); symlink("loop", (d + "/loop").c_str()); symlink("/nonexistent", (d + "/dangling").c_str()); symlink(".", (d + "/self").c_str()); mkdir((d + "/locked").c_str(), 0); 
        child("a directory of odd names (255 bytes, newline, bad UTF-8, fifo, loops)", [&] { auto w = Window::create("", 800, 600); std::string got = "(nothing)"; auto ov = FileDialogOverlay::makeOpen(std::make_shared<EventHandler>([&](UIEvent e) { got = e.stringValue; }), "", d); w->attachOverlay(ov); w->run();
            size_t n = ov->_dlg._entries.size(); for (int i = 0; i < 14; ++i) { w->fireKey("Down"); w->run(); } w->fireKey("Return"); w->run(); return std::to_string(n) + " entries; rendered every row; Return on the last gave a result of " + std::to_string(got.size()) + " bytes"; }); }
    printf("== starting points\n");
    for (std::string st : {std::string("/nonexistent/dir"), std::string("/etc/passwd"), std::string(""), std::string("relative/dir"), std::string(5000, 'x'), std::string("/tmp\0/x", 7), std::string("/proc/self/fd")})
        child(("start in \"" + (st.size() > 30 ? st.substr(0, 12) + "… (" + std::to_string(st.size()) + " bytes)" : std::string(st.c_str()) + (st.size() != strlen(st.c_str()) ? "\\0…" : "")) + "\"").c_str(), [&] { auto w = Window::create("", 800, 600); auto ov = FileDialogOverlay::makeOpen(std::make_shared<EventHandler>([](UIEvent){}), "", st); w->attachOverlay(ov); w->run();
            return "opens on \"" + ov->_dlg._current_path.substr(0, 40) + "\" with " + std::to_string(ov->_dlg._entries.size()) + " entries"; });
    printf("== saving\n");
    child("save: type a name over an existing file, Return", [&] { std::string d = base + "/save"; mkdir(d.c_str(), 0755); touch(d, "exists.txt"); auto w = Window::create("", 800, 600); std::string got = "(nothing)"; auto ov = FileDialogOverlay::makeSave(std::make_shared<EventHandler>([&](UIEvent e) { got = e.stringValue; }), "exists.txt", d); w->attachOverlay(ov); w->run(); w->fireKey("Return"); w->run(); return got == "(nothing)" ? std::string("no result yet: the dialog stays open") : "the result is \"" + got.substr(base.size()) + "\" at once"; });
    child("save: the name is \"caf\xc3\xa9\", Backspace once", [&] { auto w = Window::create("", 800, 600); auto ov = FileDialogOverlay::makeSave(std::make_shared<EventHandler>([](UIEvent){}), "caf\xc3\xa9", base); w->attachOverlay(ov); w->run(); w->fireKey("Backspace"); std::string b = ov->_dlg._filename_buf; std::string hex; for (unsigned char c : b) { char t[4]; snprintf(t, 4, "%02X ", c); hex += t; } return "the name is now " + hex + (b == "caf" ? "(\"caf\")" : "(half a character is left)"); });
    child("save: type 100,000 characters into the name", [&] { auto w = Window::create("", 800, 600); auto ov = FileDialogOverlay::makeSave(std::make_shared<EventHandler>([](UIEvent){}), "", base); w->attachOverlay(ov); w->run(); for (int i = 0; i < 100000; ++i) ov->_dlg.handleKey("a"); return "the name is " + std::to_string(ov->_dlg._filename_buf.size()) + " bytes long"; });
    if (argc > 1) { printf("== random keys and clicks on the dialog (%s rounds)\n", argv[1]); int bad = 0, rounds = atoi(argv[1]);
        for (int s = 1; s <= rounds; ++s) { fflush(stdout); pid_t pid = fork();
            if (pid == 0) { alarm(60); try { std::mt19937_64 R(s); auto w = Window::create("", 800, 600); std::shared_ptr<FileDialogOverlay> ov; auto mk = [&] { int m = R() % 4; auto h = std::make_shared<EventHandler>([](UIEvent){}); std::string st = (R()%2) ? base + "/odd" : base;
                        ov = m == 0 ? FileDialogOverlay::makeOpen(h, R()%2 ? ".txt" : "", st) : m == 1 ? FileDialogOverlay::makeSave(h, R()%2 ? "caf\xc3\xa9.txt" : "", st) : m == 2 ? FileDialogOverlay::makeDirectory(h, st) : FileDialogOverlay::makeOpenFiltered(h, {".txt", "*", ".yeet"}, st); w->attachOverlay(ov); };
                    mk(); static const char* keys[] = {"Up","Down","Return","Escape","Backspace","Delete","Left","Right","Home","End","a","Space","Shift+a","Shift+1","\xc3\xa9","/",".","Tab","Page_Down"};
                    for (int i = 0; i < 400; ++i) { switch (R() % 5) { case 0: case 1: w->fireKey(keys[R() % 19]); break; case 2: case 3: w->fireClick(80 + R() % 640, 80 + R() % 440); break; case 4: ov->onScroll((R()%2) ? 1 : -1, 400, 300); break; }
                        if (R()%3 == 0) w->run(); if (!ov->_dlg._open) { w->detachOverlay(ov); mk(); } } w->run(); } catch (const std::exception& e) { fprintf(stderr, "round %d: exception %s\n", s, e.what()); _exit(3); } _exit(0); }
            int st; waitpid(pid, &st, 0); if (!WIFEXITED(st) || WEXITSTATUS(st)) { ++bad; printf("   round %d: %s\n", s, WIFSIGNALED(st) ? strsignal(WTERMSIG(st)) : "failed"); } }
        printf("   %d of %d rounds failed\n", bad, rounds); }
    chmod((base + "/odd/locked").c_str(), 0755); system(("rm -rf " + base).c_str());
}
