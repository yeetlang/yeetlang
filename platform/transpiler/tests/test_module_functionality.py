#!/usr/bin/env python3
"""
test_module_functionality.py — Comprehensive testing for extracted module emission system

Tests the actual functionality of each extracted module to ensure they generate
correct C++ code with proper APIs, error handling, and architectural patterns.

This complements the existing test_modules.py (which tests UI compilation)
by focusing on runtime module functionality and correctness.
"""

import sys
import os
sys.path.append(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from _report import Reporter
R = Reporter("Module functionality   (extracted-module API correctness)")

from unittest.mock import Mock, MagicMock, patch
from codegen_modules import ModuleEmissionSystem

class MockCodeGenerator:
    """Mock code generator for testing modules in isolation."""
    
    def __init__(self):
        self.output = []
        self.current_stream = None
        self.indent_level = 0
        self.imported_modules = set()
        self.build_constants = {}  # Add build constants for Payload module testing
        self.build_assets = {}     # embedded asset files ([Payload file:]) — mirrors real CppCodeGen
        
    def set_stream(self, stream_name):
        self.current_stream = stream_name
        
    def emit(self, code):
        self.output.append("  " * self.indent_level + code)
        
    def blank(self):
        self.output.append("")
        
    def indent(self):
        self.indent_level += 1
        
    def dedent(self):
        self.indent_level = max(0, self.indent_level - 1)
        
    def get_output(self):
        return "\n".join(self.output)
        
    def get_output_lines(self):
        return self.output
        
    def clear(self):
        self.output = []
        self.indent_level = 0

_CORE_H = os.path.join(os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__)))),
                       "modules", "Yeet.Core", "extern", "yeet_core.h")


def test_build_module_functionality():
    """Payload: Core declares the class and its API; each program defines its
    data, the two maps, with their full names (imports step 3-6)."""
    print("🔧 Testing Payload Module Functionality...")

    codegen = MockCodeGenerator()
    codegen.build_constants["version"] = "1.0"
    modules = ModuleEmissionSystem()

    modules.emit_module_build(codegen)
    output = codegen.get_output()

    # The program defines Payload's data
    assert "::Yeet::Core::Payload::_constants()" in output, "❌ Payload constants storage missing"
    assert "::Yeet::Core::Payload::_assets()" in output, "❌ Payload assets storage missing"
    assert '{"version", "1.0"},' in output, "❌ build constant missing"
    assert "::std::unordered_map" in output, "❌ Should use hash map for O(1) lookup"
    assert "class Payload" not in output, "❌ Core declares Payload; the program defines only its data"

    # Core declares the API: static, no instances
    with open(_CORE_H) as f:
        core = f.read()
    assert "class Payload {" in core, "❌ Core doesn't declare Payload"
    assert "static ::std::string get(const ::std::string& key)" in core, "❌ Payload.get method missing"
    assert "static bool has(const ::std::string& key)" in core, "❌ Payload.has method missing"
    assert "static ::std::string file(const ::std::string& key)" in core, "❌ Payload.file method missing"
    assert "static bool hasFile(const ::std::string& key)" in core, "❌ Payload.hasFile method missing"

    print("    ✅ Core declares Payload's static API")
    print("    ✅ The program defines its data: key-value storage with hash maps")
    return True

def test_module_isolation():
    """Payload's data is emitted by itself, into the build stream.

    (Cross-module contamination checks against crypto/data/etc. were dropped
    when those inline emitters were removed — the stdlib ships as static
    headers now; only Payload's data is emitted per program.)"""
    print("\U0001F512 Testing Module Isolation...")

    modules = ModuleEmissionSystem()

    codegen1 = MockCodeGenerator()
    modules.emit_module_build(codegen1)
    assert codegen1.current_stream == "build", "\u274C Payload's data goes in the build stream"
    build_output = codegen1.get_output()
    assert "Payload::_constants()" in build_output, "\u274C Payload's data not generated"
    assert "#include" not in build_output and "namespace" not in build_output, \
           "\u274C Payload's data needs no include or namespace of its own"

    print("    \u2705 Payload's data generates independently")
    return True

def run_comprehensive_tests():
    """Run the live extracted-module functionality tests.

    Only Payload's data is emitted per program; the rest of the stdlib ships as
    static headers, so their former inline-emitter tests were removed along
    with the dead emitters."""
    tests = [
        ("Payload Module Functionality", test_build_module_functionality),
        ("Module Isolation", test_module_isolation),
    ]

    for name, test_fn in tests:
        R.run(name, test_fn)

    return R.finish() == 0

if __name__ == "__main__":
    sys.exit(0 if run_comprehensive_tests() else 1)
