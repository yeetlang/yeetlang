#include "yeet_graphics_render.h"
#include <cstdio>
#include <unistd.h>
#include <csignal>
#include <chrono>
using namespace Yeet::Graphics::Render;
int main(int argc, char** argv) {
    try {
        auto w = GLWindow::create(320, 200, "caf\xC3\xA9 \xE2\x9C\x93");
        printf("window %ldx%ld\n", (long)w->width(), (long)w->height());
        if (argc > 1) {   // the X server pid: kill it and see whether the loop notices
            kill(atoi(argv[1]), SIGKILL); usleep(300000);
            auto t0 = std::chrono::steady_clock::now(); int frames = 0; bool closed = false;
            while (std::chrono::steady_clock::now() - t0 < std::chrono::seconds(2)) { if (w->pollShouldClose()) { closed = true; break; } ++frames; usleep(10000); }
            printf("after the X server died: shouldClose %s (%d polls)\n", closed ? "became true" : "stayed false for 2 s", frames);
        }
    } catch (const Yeet::Core::Exception& e) { printf("raises: %s\n", e.what()); }
}
