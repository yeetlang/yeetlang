"""
Yeet Module Emission System
Generates C++ code for runtime modules (Timer, Payload, etc.)
"""

# Resolve ast_nodes whether this module is imported as part of the `transpiler`
# package (relative) or as a top-level module with the transpiler dir on the path.
try:
    from .ast_nodes import *
except ImportError:
    from ast_nodes import *

class ModuleEmissionSystem:
    def emit_module_build(self, codegen):
        """Emit Payload's data — always, no import needed.

        Core declares Payload (yeet_core.h: get/has/file/hasFile over two maps);
        the program defines the maps, pre-populated at compile time from:
          - yeet.json payload section  (via codegen.build_constants)
          - [Payload file:"path"] calls resolved by yeetc before generate()
        They are defined with their full names, so generated code adds nothing
        to ::Yeet (imports design D13, step 3-6).

        At runtime Payload::get(key) is just a map lookup — zero overhead.
        """
        codegen.set_stream('build')

        def _map(fn, entries):
            codegen.emit(f"const ::std::unordered_map<::std::string, ::std::string>& ::Yeet::Core::Payload::{fn}() {{")
            codegen.indent()
            codegen.emit("static const ::std::unordered_map<::std::string, ::std::string> _map = {")
            codegen.indent()
            # Sorted (C06.1): embedded files arrive in directory-listing order, which
            # differs between filesystems and checkouts; the table is a map, so its
            # written order is free — and must not depend on the machine.
            for key, value in sorted(entries.items()):
                escaped = value.replace('\\', '\\\\').replace('"', '\\"').replace('\n', '\\n').replace('\r', '\\r')
                codegen.emit(f'{{"{key}", "{escaped}"}},')
            codegen.dedent()
            codegen.emit("};")
            codegen.emit("return _map;")
            codegen.dedent()
            codegen.emit("}")

        codegen.emit("// ── Payload's data — compile-time constants and embedded files ──────")
        _map("_constants", codegen.build_constants)
        codegen.blank()
        _map("_assets", codegen.build_assets)

    def emit_module_testing(self, codegen):
        """Legacy C++ test runtime — REMOVED.

        The built-in C++ YeetTest / YeetTestRunner runtime and the _assert_*
        helper templates were deleted when the pure-Yeet test runtime became the
        only test path. The runtime now comes from platform/Testing.yeet (injected
        by yeetc.py) and a generated TestMain drives the suites. This stub remains
        only because emit_module_testing() is still called from the module-emit
        sequence; it intentionally emits nothing.
        """
        return

