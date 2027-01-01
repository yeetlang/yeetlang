// Yeet.Graphics.Bitmap with sizes and inputs a careful caller would not send.
#include "yeet_graphics_bitmap.h"
#include <cstdio>
#include <cstring>
#include <functional>
#include <new>
#include <sys/resource.h>
#include <sys/wait.h>
#include <unistd.h>
using namespace Yeet::Graphics::Bitmap;
using Yeet::Core::Bytes;
static void child(const char* what, std::function<std::string()> f, long long as_gb = 4) {
    fflush(stdout); pid_t pid = fork();
    if (pid == 0) { alarm(20); struct rlimit rl = {(rlim_t)(as_gb << 30), (rlim_t)(as_gb << 30)}; setrlimit(RLIMIT_AS, &rl); std::string r;
        try { r = f(); } catch (const Yeet::Core::Exception& e) { r = std::string("raises: ") + e.what(); }
        catch (const std::bad_alloc&) { r = "NATIVE std::bad_alloc, not a Yeet exception"; }
        catch (const std::exception& e) { r = std::string("NATIVE C++ exception, not a Yeet one: ") + e.what(); }
        printf("   %-58s -> %s\n", what, r.substr(0, 160).c_str()); fflush(stdout); _exit(0); }
    int st; waitpid(pid, &st, 0);
    if (WIFSIGNALED(st)) printf("   %-58s -> %s\n", what, WTERMSIG(st) == SIGALRM ? "HANGS" : WTERMSIG(st) == SIGSEGV ? "CRASH (SIGSEGV)" : "PROCESS KILLED");
}
static std::string dims(const Bitmap& b) { return std::to_string(b.get_width()) + "x" + std::to_string(b.get_height()) + ", isValid=" + (b.get_isValid() ? "true" : "false") + ", buffer " + std::to_string(b._rgba.size()) + " bytes"; }
int main() {
    printf("== sizes whose byte count does not fit\n");
    child("blankWidth:4294967296 height:4294967296", [] { auto b = Bitmap::blank(1LL << 32, 1LL << 32); return dims(*b); });
    child("… then setPixel:5 y:5 on it", [] { auto b = Bitmap::blank(1LL << 32, 1LL << 32); b->setPixel(5, 5, 0x11223344); return std::string("wrote; pixelAt(5,5)=") + std::to_string(b->pixelAt(5, 5)); });
    child("blankWidth:100000 height:100000 (40 GB)", [] { auto b = Bitmap::blank(100000, 100000); return dims(*b); });
    child("crop:0 y:0 width:4294967296 height:4294967296", [] { auto b = Bitmap::blank(4, 4); auto c = b->crop(0, 0, 1LL << 32, 1LL << 32); c->setPixel(9, 9, 1); return dims(*c); });
    child("resizeTo:4294967301 height:5 (2^32 + 5)", [] { auto b = Bitmap::blank(4, 4); auto c = b->resizeTo((1LL << 32) + 5, 5); return dims(*c); }, 200);
    child("resizeTo:100000 height:100000", [] { auto b = Bitmap::blank(4, 4); auto c = b->resizeTo(100000, 100000); return dims(*c); });
    printf("== paths and bytes\n");
    child("fromFile: \"<good>.png\\0.txt\"", [] { auto b = Bitmap::blank(2, 2); Bytes png = b->toBytes("png"); FILE* f = fopen("/tmp/_bm1.png", "wb"); fwrite(png._buf.data(), 1, png._buf.size(), f); fclose(f);
        auto c = Bitmap::fromFile(std::string("/tmp/_bm1.png\0.txt", 17)); return "decoded " + dims(*c); });
    child("fromFile: a directory", [] { auto c = Bitmap::fromFile("/tmp"); return dims(*c); });
    child("toBytes:\"gif\" (a format it cannot write)", [] { auto b = Bitmap::blank(2, 2); return std::to_string(b->toBytes("gif")._buf.size()) + " bytes, no error"; });
    printf("== a small file that claims a large image\n");
    child("a 16384 x 16384 PNG header, 60 bytes of file", [] {
        unsigned char png[] = {0x89,'P','N','G',0x0d,0x0a,0x1a,0x0a, 0,0,0,13,'I','H','D','R', 0,0,0x40,0, 0,0,0x40,0, 8,6,0,0,0, 0,0,0,0, 0,0,0,0,'I','D','A','T',0,0,0,0, 0,0,0,0,'I','E','N','D',0,0,0,0};
        Bytes b((const char*)png, sizeof png); auto c = Bitmap::fromBytes(b); return dims(*c); }, 8);
}
