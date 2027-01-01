// demo_ui_interactive_headless.cpp — prove the click→react→repaint loop headlessly.
//
// A Button dispatches to its own onClick handler when clicked; we install one that
// bumps a counter and updates a Label. Then we fire a synthetic click at the button
// and re-render. If interactivity works, the counter advances and the frame visibly
// changes. Saves before/after PNGs. No display needed (headless Window + blend2d).

#include "yeet_graphics_ui_headless.h"
#include "yeet_graphics_bitmap.h"
#include <cstdio>
#include <memory>

using namespace ::Yeet::Core;
using namespace ::Yeet::Graphics::Bitmap;
using namespace ::Yeet::Foundation::ControlBus;
using namespace ::Yeet::Foundation::EventLoop;
using namespace ::Yeet::Graphics::Theme;
using namespace ::Yeet::Foundation::Timer;
using namespace ::Yeet::Graphics::UI;

static void writePng(const BitmapPtr& b, const char* p) {
    Bytes png = b->toBytes("png");
    FILE* f = fopen(p, "wb"); fwrite(png._buf.data(), 1, png._buf.size(), f); fclose(f);
}

static int framesDiffer(const BitmapPtr& a, const BitmapPtr& b) {
    int d = 0;
    for (int64_t y = 0; y < a->get_height(); ++y)
        for (int64_t x = 0; x < a->get_width(); ++x)
            if (a->pixelAt(x, y) != b->pixelAt(x, y)) ++d;
    return d;
}

int main() {
    const int64_t W = 480, H = 320;
    auto ui = Window::create("interactive", W, H);
    ui->setBackground("#1e1e2e");

    auto label = std::make_shared<Label>();
    label->setText("Clicks: 0");
    ui->addChild(label, 24, 24, W - 48, 28);

    auto btn = std::make_shared<Button>();
    btn->setLabel("Click me");
    const int64_t bx = 24, by = 80, bw = 160, bh = 40;
    ui->addChild(btn, bx, by, bw, bh);

    // React to clicks via the button's direct handler: bump the counter and
    // update the label. Widgets dispatch through their own handler now, not the
    // ControlBus.
    int clicks = 0;
    btn->setEventHandler(std::make_shared<EventHandler>([&](UIEvent) {
        ++clicks;
        label->setText("Clicks: " + std::to_string(clicks));
    }));

    BitmapPtr before = ui->renderToBitmap();
    writePng(before, "interactive_before.png");

    // Fire a click at the centre of the button.
    ui->fireClick(bx + bw / 2, by + bh / 2);

    BitmapPtr after = ui->renderToBitmap();
    writePng(after, "interactive_after.png");

    int diff = framesDiffer(before, after);
    printf("click dispatched -> handler ran %d time(s); frame changed in %d pixels\n", clicks, diff);
    if (clicks == 1 && diff > 0) {
        printf("PASS — click drove a UI state change and a new frame\n");
        printf("  wrote interactive_before.png / interactive_after.png\n");
        return 0;
    }
    printf("FAIL — expected 1 click and a visible change\n");
    return 1;
}
