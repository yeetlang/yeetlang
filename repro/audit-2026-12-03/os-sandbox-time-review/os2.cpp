// Writes that fail: does anyone say so?
#include "yeet_foundation_os.h"
#include <cstdio>
#include <functional>
#include <unistd.h>
using namespace Yeet::Foundation::OS;
static void t(const char* what, std::function<std::string()> f) {
    try { std::string r = f(); printf("   no error  %-58s %s\n", what, r.c_str()); }
    catch (const Yeet::Core::Exception& e) { printf("   raises    %-58s : %s\n", what, std::string(e.what()).substr(0, 70).c_str()); }
    catch (const std::exception& e) { printf("   NATIVE    %-58s : %s\n", what, std::string(e.what()).substr(0, 80).c_str()); }
}
int main() {
    std::string dir = File::makeTempDir();
    std::string nodir = dir + "/no/such/dir/file.txt";
    std::string ro = dir + "/ro.txt"; File::write_toFile("original", ro);
    t("openForWriting: a path in a missing directory, then write:", [&] { auto f = File::openForWriting(nodir); f->write("data"); f->close(); return std::string(File::exists(nodir) ? "(file exists)" : "(NO FILE WAS WRITTEN)"); });
    t("openForAppending: same, then writeLine:", [&] { auto f = File::openForAppending(nodir); f->writeLine("data"); f->close(); return std::string(File::exists(nodir) ? "(file exists)" : "(NO FILE WAS WRITTEN)"); });
    t("open: (read-only handle), then write:", [&] { auto f = File::open(ro); f->write("CHANGED"); f->close(); return "(file now: " + File::readAll(ro) + ")"; });
    t("openForWriting:/dev/full then write: (disk full)", [&] { auto f = File::openForWriting("/dev/full"); f->write("data"); f->close(); return std::string("(4 bytes went nowhere)"); });
    t("openForWriting:/dev/full then writeBytes:", [&] { auto f = File::openForWriting("/dev/full"); f->writeBytes(Yeet::Core::Bytes(std::string("data"))); f->close(); return std::string(""); });
    t("File write:toFile:/dev/full (disk full)", [&] { File::write_toFile("data", "/dev/full"); return std::string("(4 bytes went nowhere)"); });
    t("OS write:toFile:/dev/full", [&] { OS::write_toFile("data", "/dev/full"); return std::string("(4 bytes went nowhere)"); });
    t("write:toFileAtomically: into a missing directory", [&] { File::write_toFileAtomically("data", nodir); return std::string(""); });
    printf("== delete\n");
    std::string dangling = dir + "/dangling"; (void)!symlink("/nonexistent-target", dangling.c_str());
    t("delete: a dangling symlink", [&] { File::delete_file(dangling); return std::string("(deleted)"); });
    std::string full = dir + "/sub"; OS::mkdir(full); File::write_toFile("x", full + "/f");
    t("delete: a directory that is not empty", [&] { File::delete_file(full); return std::string("(deleted)"); });
    printf("== read\n");
    t("readBytes: 1 TiB from a 8-byte file", [&] { auto f = File::open(ro); auto b = f->readBytes(1LL << 40); return std::to_string(b._buf.size()) + " bytes"; });
    t("readAll: a directory", [&] { return File::readAll(dir); });
    t("open: a directory, then readLine", [&] { auto f = File::open(dir); auto l = f->readLine(); return std::string(l ? "a line" : "nil"); });
    t("modifiedTime: a missing file", [&] { return std::to_string(File::modifiedTime(dir + "/nope")); });
}
