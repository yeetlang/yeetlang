// test_file_dialog_overlay.cpp — the file dialog as a FileDialogOverlay
// (WINDOW-OVERLAYS). Driven through the headless backend, so it runs in CI with
// no display server — which is the whole point: the welded _file_dialog was a
// no-op stub headless and could never be exercised there. Now the dialog is a
// capturing Overlay on the stack, and this drives it end-to-end:
//
//   1. showSaveDialog opens a capturing modal (the stack captures input).
//   2. fireKey("Return") confirms -> the onResult continuation fires with the
//      chosen path -> the dialog clears _open -> the stack detaches it.
//   3. fireKey("Escape") cancels -> onResult fires with an empty path (cancel).
//   4. two dialogs: the second stands in line (queue arbiter), presented when the
//      first dismisses — the behaviour the welded single _file_dialog could not give.
#include "yeet_graphics_ui_widgets.h"
#include "yeet_graphics_ui_headless.h"
#include <cstdio>
#include <string>

using namespace ::Yeet::Graphics::UI;

static int checks = 0, fails = 0;
static void ok(bool cond, const char* msg) {
    ++checks;
    if (!cond) { ++fails; printf("  FAIL: %s\n", msg); }
    else       { printf("  ok  : %s\n", msg); }
}

// A result sink: an EventHandler that records what the dialog delivered.
struct Sink {
    bool  fired = false;
    ::std::string path;
    ::std::shared_ptr<EventHandler> handler() {
        return ::std::make_shared<EventHandler>([this](UIEvent e) {
            fired = true; path = e.stringValue;
        });
    }
};

int main() {
    // ── 1 + 2: open a save dialog, confirm with Return, result continuation fires ──
    {
        auto win = Window::create("fd-confirm", 800, 600);
        Sink sink;
        win->attachOverlay(FileDialogOverlay::makeSave(sink.handler(), "notes.txt"));
        ok(win->_overlay_stack.capturesInput(), "an open file dialog captures input (modal)");
        ok(!sink.fired, "the continuation has not fired before a choice is made");

        win->fireKey("Return");   // -> deliverKey -> FileDialogOverlay::onKey -> _confirm()
        ok(sink.fired, "Return fires the onResult continuation");
        ok(sink.path.size() >= 9 &&
           sink.path.compare(sink.path.size() - 9, 9, "notes.txt") == 0,
           "the confirmed path ends with the save filename");
        ok(!win->_overlay_stack.capturesInput(),
           "confirming dismisses the dialog (the stack detaches it)");
    }

    // ── 3: cancel with Escape delivers an empty path and dismisses ──
    {
        auto win = Window::create("fd-cancel", 800, 600);
        Sink sink;
        win->attachOverlay(FileDialogOverlay::makeOpen(sink.handler()));   // OPEN mode
        ok(win->_overlay_stack.capturesInput(), "the open dialog is modal");
        win->fireKey("Escape");                  // -> _cancel()
        ok(sink.fired, "Escape fires the onResult continuation");
        ok(sink.path.empty(), "cancel delivers an empty path");
        ok(!win->_overlay_stack.capturesInput(), "cancelling dismisses the dialog");
    }

    // ── 4: a second dialog queues behind the first (the queue arbiter) ──
    {
        auto win = Window::create("fd-queue", 800, 600);
        Sink first, second;
        win->attachOverlay(FileDialogOverlay::makeSave(first.handler(), "first.txt"));
        win->attachOverlay(FileDialogOverlay::makeSave(second.handler(), "second.txt"));   // stands in line
        ok(win->_overlay_stack.capturesInput(), "a modal is active");
        ok(win->_overlay_stack._queue.size() == 1, "the second dialog is queued, not stacked");

        win->fireKey("Return");   // confirm the first
        ok(first.fired && !first.path.empty(), "the first dialog confirmed");
        ok(!second.fired, "the second has not fired yet");
        ok(win->_overlay_stack.capturesInput(), "the second dialog was promoted and is now active");

        win->fireKey("Return");   // confirm the promoted second
        ok(second.fired, "the promoted second dialog confirmed");
        ok(!win->_overlay_stack.capturesInput(), "both dialogs are now dismissed");
    }

    printf("\n%d/%d checks passed\n", checks - fails, checks);
    return fails ? 1 : 0;
}
