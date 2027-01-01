#include "yeet_graphics_render.h"
#include <cstdio>
#include <unistd.h>
using namespace Yeet::Graphics::Render;
int main() { auto w = GLWindow::create(320, 200, "caf\xC3\xA9"); w->pollShouldClose(); fflush(stdout); sleep(3); }
