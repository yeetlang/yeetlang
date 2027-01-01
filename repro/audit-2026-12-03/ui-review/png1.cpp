#include "yeet_graphics_ui_headless.h"
#include <sys/wait.h>
#include <unistd.h>
using namespace Yeet::Graphics::UI;
static void child(const char* what, std::function<std::string()> f) {
    fflush(stdout); pid_t pid = fork();
    if (pid == 0) { alarm(20); std::string r; try { r = f(); } catch (const std::exception& e) { r = std::string("exception: ") + e.what(); } printf("   %-50s -> %s\n", what, r.c_str()); fflush(stdout); _exit(0); }
    int st; waitpid(pid, &st, 0); if (WIFSIGNALED(st)) printf("   %-50s -> %s\n", what, WTERMSIG(st) == SIGSEGV ? "CRASH (SIGSEGV)" : strsignal(WTERMSIG(st)));
}
int main() {
    static const unsigned char hdr[] = {0x89,'P','N','G',0x0d,0x0a,0x1a,0x0a, 0,0,0,13,'I','H','D','R', 0,0,0x4e,0x20, 0,0,0x4e,0x20, 8,6,0,0,0, 0,0,0,0};
    for (int n : {33, 40, 57, 100, 4096}) { std::string p = "/tmp/_png1_" + std::to_string(n) + ".png"; FILE* f = fopen(p.c_str(), "wb"); fwrite(hdr, 1, sizeof hdr, f); for (int i = sizeof hdr; i < n; ++i) fputc(0, f); fclose(f);
        child(("a PNG header and nothing else, " + std::to_string(n) + " bytes").c_str(), [&] { auto w = Window::create("", 100, 100); auto im = std::make_shared<Image>(); im->setFile(p); w->addChild(im, 0, 0, 100, 100); w->run(); return std::string("the frame is drawn"); }); unlink(p.c_str()); }
}
