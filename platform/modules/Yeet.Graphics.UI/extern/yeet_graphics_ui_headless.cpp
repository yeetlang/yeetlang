// yeet_graphics_ui_headless.cpp
// Headless UI Window implementations are inline in yeet_graphics_ui_headless.h
// (same rationale as yeet_graphics_ui.cpp: templates, lambdas, Blend2D render code).
//
// It carries no stb_image_write: renderToPng encodes through Bitmap, which owns
// the stb codecs, with internal linkage (imports step 3-8b; this library defined
// stb_image_write's 16 unprefixed symbols before, contract R2).
// SPDX-License-Identifier: GPL-3.0-or-later WITH Yeet-Runtime-Library-Exception-1.0
// Part of the Yeet Runtime Library: GPLv3 with the Yeet Runtime Library Exception
// (LICENSE.RUNTIME-EXCEPTION at the repository root). A program built with Yeet may
// include this code and be distributed under terms of its author's choice.
#include "yeet_graphics_ui_headless.h"

namespace Yeet::Graphics::UI {
// UI module (headless) — all implementations inline in yeet_graphics_ui_headless.h
}  // namespace Yeet::Graphics::UI
