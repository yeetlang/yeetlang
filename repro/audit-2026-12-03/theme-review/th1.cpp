// Yeet.Graphics.Theme with theme files a careful author would not write.
#include "yeet_graphics_theme.h"
#include <chrono>
#include <cstdio>
#include <functional>
#include <sys/resource.h>
#include <sys/wait.h>
#include <unistd.h>
using namespace Yeet::Graphics::Theme;
static void child(const char* what, std::function<std::string()> f, int secs = 20) {
    fflush(stdout); pid_t pid = fork();
    if (pid == 0) { alarm(secs); struct rlimit rl = {4LL << 30, 4LL << 30}; setrlimit(RLIMIT_AS, &rl); int dn = open("/dev/null", 1); dup2(dn, 2); std::string r;
        try { r = f(); } catch (const Yeet::Core::Exception& e) { r = std::string("raises: ") + e.what(); }
        catch (const std::bad_alloc&) { r = "OUT OF MEMORY (native std::bad_alloc under a 4 GiB limit)"; }
        catch (const std::exception& e) { r = std::string("NATIVE C++ exception, not a Yeet one: ") + e.what(); }
        printf("   %-62s -> %s\n", what, r.substr(0, 150).c_str()); fflush(stdout); _exit(0); }
    int st; waitpid(pid, &st, 0);
    if (WIFSIGNALED(st)) printf("   %-62s -> %s\n", what, WTERMSIG(st) == SIGALRM ? "HANGS (stopped by the probe)" : WTERMSIG(st) == SIGSEGV ? "CRASH (SIGSEGV)" : "PROCESS KILLED");
}
static long ms(std::chrono::steady_clock::time_point t0) { return (long)std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count(); }
int main() {
    printf("== the editing registry and the live one\n");
    child("load a live theme, then loadEditingFromFile: (as its route does)", [] {
        ThemeRegistry::instance().loadFromString(R"({"button": {"fontSize": 20}})");
        // the route: ThemeRegistry::editing().clearStyles(); ThemeRegistry::editing().loadFromFile(path)
        THEME_EDITING_CLEAR; ThemeRegistry::editing().loadFromFile("/tmp/_no_such_theme.json");
        return std::string("the LIVE registry ") + (ThemeRegistry::instance().hasRole("button") ? "still has its button role" : "has LOST its button role"); });
    printf("== values of the wrong kind\n");
    child("\"fontSize\": \"big\"", [] { ThemeRegistry r; r.loadFromString(R"({"label": {"fontSize": "big"}})"); auto s = r.styleFor("label"); return "fontSize=" + std::to_string(s.fontSize) + (s.isSet("fontSize") ? " (marked as set)" : " (not set)"); });
    child("\"padding\": true", [] { ThemeRegistry r; r.loadFromString(R"({"label": {"padding": true}})"); auto s = r.styleFor("label"); return "paddingTop=" + std::to_string(s.paddingTop) + (s.isSet("paddingTop") ? " (marked as set)" : " (not set)"); });
    printf("== size\n");
    child("a chain of 200,000 roles, each extending the one before", [] { std::string t = "{\"r0\": {\"fontSize\": 9}"; for (int i = 1; i < 200000; ++i) t += ",\"r" + std::to_string(i) + "\": {\"extends\": \"r" + std::to_string(i - 1) + "\"}"; t += "}";
        ThemeRegistry r; auto t0 = std::chrono::steady_clock::now(); r.loadFromString(t); return "loaded in " + std::to_string(ms(t0)) + " ms; last role fontSize=" + std::to_string(r.styleFor("r199999").fontSize); }, 30);
    child("a chain of 3,000 roles", [] { std::string t = "{\"r0\": {\"fontSize\": 9}"; for (int i = 1; i < 3000; ++i) t += ",\"r" + std::to_string(i) + "\": {\"extends\": \"r" + std::to_string(i - 1) + "\"}"; t += "}";
        ThemeRegistry r; auto t0 = std::chrono::steady_clock::now(); r.loadFromString(t); return "loaded in " + std::to_string(ms(t0)) + " ms; last role fontSize=" + std::to_string(r.styleFor("r2999").fontSize); }, 30);
    child("60,000 unrelated roles", [] { std::string t = "{"; for (int i = 0; i < 60000; ++i) t += (i ? "," : "") + std::string("\"r") + std::to_string(i) + "\": {\"fontSize\": 9}"; t += "}";
        ThemeRegistry r; auto t0 = std::chrono::steady_clock::now(); r.loadFromString(t); return "loaded in " + std::to_string(ms(t0)) + " ms"; }, 30);
    printf("== broken text\n");
    child("a theme cut off inside a string: {\"a\": {\"font\": \"x", [] { ThemeRegistry r; r.loadFromString("{\"a\": {\"font\": \"x"); return std::string("returned"); });
    child("a theme ending in a backslash inside a string", [] { ThemeRegistry r; r.loadFromString("{\"a\": \"x\\"); return std::string("returned"); });
    printf("== loadFromFile\n");
    child("loadFromFile:\"/tmp\" (a directory)", [] { ThemeRegistry r; r.loadFromFile("/tmp"); return std::string("returned"); });
    child("loadFromFile:\"/dev/zero\"", [] { ThemeRegistry r; r.loadFromFile("/dev/zero"); return std::string("returned"); }, 10);
    child("loadFromFile:\"<good>.json\\0.txt\"", [] { FILE* f = fopen("/tmp/_th1.json", "w"); fputs(R"({"button": {"fontSize": 20}})", f); fclose(f); ThemeRegistry r; r.loadFromFile(std::string("/tmp/_th1.json\0.txt", 18)); return std::string(r.hasRole("button") ? "loaded the file named before the NUL" : "loaded nothing"); });
}
