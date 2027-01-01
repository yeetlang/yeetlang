#include "yeet_graphics_ui.h"
#include <chrono>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
using namespace Yeet::Graphics::UI;
static long ms(std::chrono::steady_clock::time_point t0) { return (long)std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count(); }
static void child(const char* what, std::function<std::string()> f, int secs = 20) {
    fflush(stdout); pid_t pid = fork();
    if (pid == 0) { alarm(secs); std::string r; try { r = f(); } catch (const Yeet::Core::Exception& e) { r = std::string("raises: ") + e.what(); }
        catch (const std::exception& e) { r = std::string("NATIVE C++ exception: ") + e.what(); }
        printf("   %-62s -> %s\n", what, r.substr(0, 170).c_str()); fflush(stdout); _exit(0); }
    int st; waitpid(pid, &st, 0);
    if (WIFSIGNALED(st)) printf("   %-62s -> %s\n", what, WTERMSIG(st) == SIGALRM ? "HANGS (stopped by the probe)" : WTERMSIG(st) == SIGSEGV ? "CRASH (SIGSEGV)" : strsignal(WTERMSIG(st)));
}
static void savepng(int w, int h, uint32_t rgba, const std::string& path) { auto b = Yeet::Graphics::Bitmap::Bitmap::blank(w, h); if (rgba) for (int y = 0; y < h; ++y) for (int x = 0; x < w; ++x) b->setPixel(x, y, rgba); auto by = b->toBytes("png"); FILE* f = fopen(path.c_str(), "wb"); fwrite(by._buf.data(), 1, by._buf.size(), f); fclose(f); }
static long rss_mb() { long pages = 0, r = 0; FILE* f = fopen("/proc/self/statm", "r"); fscanf(f, "%ld %ld", &pages, &r); fclose(f); return r * 4096 / (1 << 20); }
int main() {
    printf("== a window with no display (title \"\"), then the size hints\n");
    child("[win setMinSize:200 height:100]", [] { auto w = Window::create("", 300, 200); w->setMinSize(200, 100); return std::string("returns"); });
    child("[win setFixedSize:200 height:100]", [] { auto w = Window::create("", 300, 200); w->setFixedSize(200, 100); return std::string("returns"); });
    printf("== Image\n");
    auto img_frame = [](const std::string& path, int frames = 1) { auto w = Window::create("", 300, 200); auto im = std::make_shared<Image>(); im->setFile(path); w->addChild(im, 0, 0, 300, 200); for (int i = 0; i < frames; ++i) { w->_bg_dirty = true; im->_dirty = true; w->renderToBitmap(); } };
    child("the file is a FIFO nobody writes to", [&] { unlink("/tmp/_misc1_fifo"); mkfifo("/tmp/_misc1_fifo", 0644); img_frame("/tmp/_misc1_fifo"); return std::string("the frame is drawn"); }, 8);
    child("the file is /dev/zero", [&] { img_frame("/dev/zero"); return std::string("the frame is drawn"); }, 8);
    child("an 11000 x 11000 PNG", [&] { savepng(11000, 11000, 0, "/tmp/_misc1_big.png"); struct stat st; stat("/tmp/_misc1_big.png", &st); long before = rss_mb(); img_frame("/tmp/_misc1_big.png"); return "file is " + std::to_string(st.st_size / 1024) + " KB on disk; showing it once adds " + std::to_string(rss_mb() - before) + " MB to the process"; }, 60);
    child("200 different 1000 x 1000 images shown one after another", [&] { savepng(1000, 1000, 0, "/tmp/_misc1_src.png"); long before = rss_mb(); auto w = Window::create("", 300, 200); auto im = std::make_shared<Image>(); w->addChild(im, 0, 0, 300, 200);
        for (int i = 0; i < 200; ++i) { std::string p = "/tmp/_misc1_i" + std::to_string(i) + ".png"; link("/tmp/_misc1_src.png", p.c_str()); im->setFile(p); w->_bg_dirty = true; w->renderToBitmap(); unlink(p.c_str()); } return "the process grew by " + std::to_string(rss_mb() - before) + " MB"; }, 120);
    child("the file changes on disk after it was shown", [&] { savepng(50, 50, 0xFF0000FF, "/tmp/_misc1_c.png"); auto w = Window::create("", 100, 100); auto im = std::make_shared<Image>(); im->setFile("/tmp/_misc1_c.png"); im->setScaleMode("stretch"); w->addChild(im, 0, 0, 100, 100); w->renderToBitmap(); long p1 = w->pixelAt(50, 50);
        sleep(2); savepng(50, 50, 0x0000FFFF, "/tmp/_misc1_c.png"); w->_bg_dirty = true; im->_dirty = true; w->renderToBitmap(); long p2 = w->pixelAt(50, 50); char t[80]; snprintf(t, 80, "first %06lx, after the file changed %06lx", p1 & 0xffffff, p2 & 0xffffff); return std::string(t) + (p1 == p2 ? " (the old picture)" : " (the new picture)"); }, 30);
    system("rm -f /tmp/_misc1_*");
}
