// Which Foundation.OS calls let a native C++ exception (not a Yeet exception) escape?
// A Yeet `catch` does not see those: the program ends.
#include "yeet_foundation_os.h"
#include <cstdio>
#include <functional>
#include <unistd.h>
#include <sys/stat.h>
using namespace Yeet::Foundation::OS;
static int native = 0, yeet = 0, okc = 0;
static void t(const char* what, std::function<std::string()> f) {
    try { std::string r = f(); ++okc; printf("   ok      %-44s -> %s\n", what, r.substr(0, 60).c_str()); }
    catch (const Yeet::Core::Exception& e) { ++yeet; printf("   yeet    %-44s : %s\n", what, std::string(e.what()).substr(0, 70).c_str()); }
    catch (const std::exception& e) { ++native; printf("   NATIVE  %-44s : %s\n", what, std::string(e.what()).substr(0, 90).c_str()); }
}
#define B(x) ((x) ? std::string("true") : std::string("false"))
int main() {
    std::string dir = File::makeTempDir();
    std::string loop = dir + "/loop"; (void)!symlink("loop", loop.c_str());
    std::string locked = dir + "/locked"; mkdir(locked.c_str(), 0); 
    std::string inlocked = locked + "/x";
    std::string longp = dir + "/" + std::string(5000, 'a');
    std::string nul = dir + std::string("/a\0b", 4);
    std::string missing = dir + "/missing/deeper";
    std::string file = dir + "/file"; File::write_toFile("hello", file);
    std::string underfile = file + "/child";
    struct { const char* n; std::string p; } paths[] = { {"symlink loop", loop}, {"inside a 000 dir", inlocked}, {"5000-char name", longp}, {"missing parent", missing}, {"under a regular file", underfile}, {"NUL in path", nul} };
    bool root = geteuid() == 0;
    printf("(running as %s)\n", root ? "root: permission cases will not fail" : "a normal user");
    for (auto& pp : paths) {
        std::string p = pp.p; std::string n = pp.n; auto L = [&](const char* fn) { static std::string s; s = std::string(fn) + " [" + n + "]"; return s.c_str(); };
        t(L("File exists:"), [&] { return B(File::exists(p)); });
        t(L("Path exists:"), [&] { return B(Path::exists(p)); });
        t(L("Path isFile:"), [&] { return B(Path::isFile(p)); });
        t(L("Path isDirectory:"), [&] { return B(Path::isDirectory(p)); });
        t(L("OS isDirectory:"), [&] { return B(OS::isDirectory(p)); });
        t(L("Path normalize:"), [&] { return Path::normalize(p); });
        t(L("Path absolute:"), [&] { return Path::absolute(p); });
        t(L("Path root:contains:"), [&] { return B(Path::contains(dir, p)); });
        t(L("File createDirectory:"), [&] { File::createDirectory(p); return std::string("created"); });
        t(L("OS mkdir:"), [&] { OS::mkdir(p); return std::string("created"); });
        t(L("File readAll:"), [&] { return File::readAll(p); });
        t(L("File list:"), [&] { return std::to_string(File::list(p).size()); });
        t(L("OS listDir:"), [&] { return std::to_string(OS::listDir(p).size()); });
        t(L("File modifiedTime:"), [&] { return std::to_string(File::modifiedTime(p)); });
        t(L("OS fileSize:"), [&] { return std::to_string(OS::fileSize(p)); });
        t(L("File delete:"), [&] { File::delete_file(p); return std::string("deleted"); });
        t(L("File write:toFile:"), [&] { File::write_toFile("x", p); return std::string("written"); });
        t(L("OS copyFile:to:"), [&] { OS::copyFile(file, p); return std::string("copied"); });
        t(L("OS copyFile(from):"), [&] { OS::copyFile(p, dir + "/dst"); return std::string("copied"); });
        t(L("OS moveFile(from):"), [&] { OS::moveFile(p, dir + "/dst2"); return std::string("moved"); });
        t(L("File stat:"), [&] { return std::to_string(File::stat(p).size()); });
        t(L("File open:"), [&] { auto f = File::open(p); return std::string("opened"); });
        t(L("OS setCurrentDirectory:"), [&] { OS::setCurrentDirectory(p); return std::string("changed"); });
        t(L("write:toFileAtomically:"), [&] { File::write_toFileAtomically("x", p); return std::string("written"); });
    }
    chmod(locked.c_str(), 0700);
    printf("\n%d ok, %d Yeet exceptions, %d NATIVE exceptions\n", okc, yeet, native);
}
