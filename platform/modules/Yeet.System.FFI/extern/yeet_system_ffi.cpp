// yeet_system_ffi.cpp — Yeet Standard Library: FFI Module
//
// INTENTIONALLY EMPTY translation unit.
//
// The `Pointer` type is header-only — every definition is `inline` in
// yeet_system_ffi.h. This .cpp exists solely so the module has a source file
// for its library: the SDK's CMakeLists builds libyeet_system_ffi.a from the
// sources FFI's manifest names (`add_library(yeet_system_ffi STATIC
// src/yeet_system_ffi.cpp)`), and a monolithic build compiles them too. The
// resulting archive is empty, which is fine.
// SPDX-License-Identifier: GPL-3.0-or-later WITH Yeet-Runtime-Library-Exception-1.0
// Part of the Yeet Runtime Library: GPLv3 with the Yeet Runtime Library Exception
// (LICENSE.RUNTIME-EXCEPTION at the repository root). A program built with Yeet may
// include this code and be distributed under terms of its author's choice.

#include "yeet_system_ffi.h"
