#include "yeet_foundation_os.h"
#include <cstdio>
#include <functional>
using namespace Yeet::Foundation::OS;
static void t(const char* what, std::function<std::string()> f) {
    try { std::string r = f(); printf("   returns   %-52s %s\n", what, r.c_str()); }
    catch (const Yeet::Core::Exception& e) { printf("   raises    %-52s : %s\n", what, std::string(e.what()).substr(0, 90).c_str()); }
    catch (const std::exception& e) { printf("   NATIVE    %-52s : %s\n", what, std::string(e.what()).substr(0, 80).c_str()); }
}
int main() {
    t("Process run: a program that does not exist", [] { auto r = Process::run({"/no/such/program", "arg"}); return "exit code " + std::to_string(r._exitCode) + ", stderr \"" + r._stderr.toString() + "\""; });
    t("Process start: a program that does not exist", [] { auto p = Process::start({"no-such-program-xyz"}); return "started; wait -> " + std::to_string(p->wait()); });
    t("Process run:directory: a directory that does not exist", [] { auto r = Process::runInDir({"true"}, "/no/such/dir"); return "exit code " + std::to_string(r._exitCode); });
    t("Process run: sh -c 'exit 127' (a real 127)", [] { auto r = Process::run({"sh", "-c", "exit 127"}); return "exit code " + std::to_string(r._exitCode); });
    t("OS exec: \"exit 3\"", [] { return std::to_string(OS::exec("exit 3")); });
    t("OS shell: \"kill -9 $$\"", [] { return std::to_string(OS::shell("kill -9 $$")); });
    t("OS shellCapture: \"echo hi; exit 5\"", [] { return "\"" + OS::shellCapture("echo hi; exit 5") + "\""; });
    t("OS shellCapture: a command that does not exist", [] { return "\"" + OS::shellCapture("no-such-command-xyz 2>/dev/null") + "\""; });
}
