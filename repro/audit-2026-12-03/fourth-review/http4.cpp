// Fourth adversarial pass — Yeet.Net.HTTP.
#include "yeet_net_http.h"
#include <iostream>
#include <csignal>
#include <unistd.h>
#include <sys/wait.h>
using namespace Yeet::Net::HTTP;
// Run f in a child, so a crash is reported instead of ending the harness.
template <class F> static void guarded(const char* what, F f) {
    std::cout << "   " << what << ": " << std::flush;
    pid_t pid = fork();
    if (pid == 0) { try { f(); std::cout << "returned normally\n" << std::flush; } catch (std::exception& e) { std::cout << "threw: " << e.what() << "\n" << std::flush; } _exit(0); }
    int st = 0; waitpid(pid, &st, 0);
    if (WIFSIGNALED(st)) std::cout << "CRASHED with signal " << WTERMSIG(st) << (WTERMSIG(st) == SIGSEGV ? " (SIGSEGV)" : "") << "\n";
}
int main(int, char** argv) {
    std::string P = argv[1], A = "http://127.0.0.1:" + P, which = argv[2];
    if (which == "nil") {
        std::cout << "== a nil handler / sink\n";
        guarded("HTTPStream stream:… handler:nil", [&]{ HTTPStream::stream(A + "/sse", "{}", {}, nullptr); });
        guarded("HTTPStream streamRequest:… sink:nil", [&]{ HTTPStream::streamRequest("GET", A + "/x", "", {}, nullptr, nullptr); });
    }
    if (which == "ows") {
        std::cout << "== a header whose value follows a TAB and has trailing spaces (RFC 9110 allows both)\n";
        auto o = HTTPOptions::create(); o->setFollowRedirects(false);
        auto r = HTTP::getWithOptions(A + "/tabloc", o);
        std::cout << "   header:\"Location\" -> [" << r.header("Location") << "]\n";
        try { auto r2 = HTTP::get(A + "/tabloc"); std::cout << "   following it -> status " << r2.status << "\n"; }
        catch (std::exception& e) { std::cout << "   following it -> THREW: " << e.what() << "\n"; }
    }
    return 0;
}
