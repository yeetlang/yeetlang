"""
Yeet Language C++ Code Generator
Walks the AST and emits C++ code.
"""

from typing import List, Optional, Dict, Set
from .ast_nodes import *
from .codegen_semantics import check_semantics

# CppCodeGen is assembled from the codegen_*.py modules: most of its methods are
# one-line delegators to the module-level functions imported below, which hold
# the implementations. Several of those functions carry an `_original` suffix
# (`_gen_class_original`, `_gen_expr_original`, ...) for historical reasons;
# they are the live code. (The fallback copies that ran only if a module failed
# to import, the vestigial *GenerationModule classes, and the inline-UI codegen
# are gone: imports step 3-2.)
from .codegen_types import TypeMappingModule, VALUE_CPP, _is_enum_type, _registry_enum_case, _stdlib_type_to_cpp, _access_op, _SHARED_TYPES as _NATIVE_SHARED_TYPES, _VALUE_TYPES as _NATIVE_VALUE_TYPES
from .codegen_modules import ModuleEmissionSystem
from .codegen_classes import (
    gen_protocol, gen_enum, _gen_class_original,
    _is_yeettest_subclass, _is_ytobject_subclass, _has_describe_method,
    _overrides_native_string_method,
    _gen_default_describe, gen_class_member, _find_super_init_call,
    _gen_init_original, _gen_method_original, _gen_computed_property_original,
    get_class_protocols, _is_container_type, gen_param_list, template_params, method_cpp_name,
    _class_uses_metaclass, _iter_class_methods, _ancestor_has_class_method,
    _resolve_class_method,
    _begin_member, _end_member, flush_deferred_definitions, _method_is_overridden,
    _iter_instance_methods, _self_send_impl_name,
)
from .codegen_statements import (
    _gen_statement_original, gen_var_decl, gen_assignment,
    _collect_chain, _wrap_condition, gen_if, gen_guard, gen_match,
    gen_try_catch, gen_repeat, gen_until,
)
from .codegen_expressions import _iter_property_decls
from .codegen_readonly import (promote_object_class_consts as _promote_object_class_consts,
                               immutability_obstacle as _immutability_obstacle)
from .codegen_expressions import (
    _infer_type, _get_direct_property_type, _get_property_type, _find_property_decl,
    _gen_expr_as_string_original, _gen_expr_as_double_original,
    _gen_expr_original, _gen_throw_expr_original,
    _gen_enum_literal_original, _gen_dot_access_original, _dot_query_refused,
    _gen_optional_dot_access, _gen_optional_message_send,
    gen_closure, gen_closure_expr, gen_callback_object,
    gen_stmt_inline, gen_match_inline, gen_if_inline,
    gen_repeat_inline, gen_main_if_needed, flatten_members,
)
from .codegen_messages import (
    _gen_message_send_original, _gen_super_message_send, gen_format_with, _gen_arg,
    _self_send_direct,
)
# The stdlib ships as static headers (yeet_*.h, named by the manifests);
# emit_header includes the ones a program links.
from .codegen_runtime import emit_header, PLATFORM_DIR as _PLATFORM_DIR

# CodeGenError lives in codegen_core as the single source of truth, and is
# re-exported here. Previously codegen.py defined its own identical class, which
# meant sub-modules raising codegen_core.CodeGenError were NOT caught by
# yeetc.py (which catches transpiler.codegen.CodeGenError) — their diagnostics
# crashed with a traceback. Unifying the class fixes that for every raise site.
from .codegen_core import CodeGenError, STRING_BUILTIN_PROPERTIES, cmake_hardening_lines as _cmake_hardening_lines
from .cpp_names import CPP_KEYWORDS as _L1_KEYWORDS
from . import modpaths as _modpaths
from .scalar_escape import analyse_before_body as _analyse_scalar_escape

# Tranche 1 raw carriers (sessions 2a Int, 2b Float/Bool): the C++ type an eligible
# local is declared as, the helper every store goes through, and its zero.
RAW_CARRIERS = {
    "Int":   ("int64_t", "yeet_arg_int",   "0"),
    "Float": ("double",  "yeet_arg_float", "0.0"),
    "Bool":  ("bool",    "yeet_arg_bool",  "false"),
}   # tranche 1: eligibility (emission + --value-report)
from . import platform_dirs as _platform_dirs
from . import qualify as _qualify
from . import cpp_names as _cpp_names
from . import resolve_names as _resolve_names
from . import srcpaths as _srcpaths

_types_module = TypeMappingModule()
_modules_system = ModuleEmissionSystem()


# ─────────────────────────────────────────────────────────────────────────────
# Native ownership-analysis integration
#
# The ARC ownership analysis (the strong/weak inference, Tarjan SCC cycle
# detection, and tier rules) is preferentially run by a compiled Yeet-native
# binary (built from yeet_ownership/ownership_app.yeet), mirroring the lexer and
# parser. The bridge feeds it a small tab-separated digest of the class graph
# (the inputs the algorithm actually consumes — props and explicit annotations,
# extracted from the AST by Python) and reads back a JSON record of decisions,
# reasons, notes, unresolved cycles, and reference edges.
#
# Policy: native is the source of truth; a genuine result is used; a malfunction
# (missing→silent, or crash/garbage) falls back to the Python analysis so the
# build still completes, but the failure is flagged so the run exits non-zero
# (via native_divergence._flag_native_divergence). Opt out with
# YEET_PARSER_STRICT=0.
# ─────────────────────────────────────────────────────────────────────────────

import os as _own_os
import sys as _own_sys
import json as _own_json
import subprocess as _own_subprocess
import tempfile as _own_tempfile
from pathlib import Path as _OwnPath

from .native_divergence import _flag_native_divergence, _strict_signaling_enabled
from . import ownership_analysis as _ownership_analysis



# Bound the native-subprocess call so a hung or infinite-looping binary can't
# hang the whole compiler (adversarial handoff §1.1). TimeoutExpired is a
# subprocess.SubprocessError, so it folds into the existing "native malfunction →
# Python fallback (+ divergence flag)" path in _analyse_ownership. Override with
# YEET_NATIVE_TIMEOUT (seconds); 0 or a bad value disables the bound.
def _native_timeout():
    raw = _own_os.environ.get("YEET_NATIVE_TIMEOUT")
    if raw is None:
        return 120.0
    try:
        val = float(raw)
    except ValueError:
        return 120.0
    return val if val > 0 else None


def _ownership_binary_path():
    # YEET_OWNERSHIP_BIN, else the active SDK's bin/ownership_app when it was built from this
    # tree's yeet_ownership/ source
    from . import frontend_bins      # codegen is always imported as transpiler.codegen
    return frontend_bins.native_bin("ownership")


class _NativeOwnershipError(Exception):
    """Raised when the binary's output can't be used — triggers Python fallback."""


def _ownership_announce(message: str) -> None:
    print(f"[ownership] {message}", file=_own_sys.stderr)


from .bandolier import RouteArity as _RouteArity

class CppCodeGen:
    # `check --json`: when a list, warnings and notes are appended to it as
    # diagnostics ({"severity", "kind", "file", "line", "col", "message", "hint", "note"}) instead
    # of printed. yeetc's _cmd_check_json sets it for the run and clears it after.
    diagnostic_sink = None

    def _sink_diag(self, severity, kind, line, message, hint="", file=None):
        """Append to diagnostic_sink; True when there is one (the caller then prints nothing)."""
        sink = type(self).diagnostic_sink
        if sink is None:
            return False
        import os as _os
        f = file or getattr(self, 'current_source_file', None) or getattr(self, 'yeet_source_file', '') or ''
        sink.append({"severity": severity, "kind": kind, "file": _os.path.abspath(f) if f else "",
                     "line": int(line) if line else 1, "col": 1, "message": str(message).strip(),
                     "hint": str(hint or "").strip(), "note": ""})
        return True

    # Codegen output streams, in the order result() concatenates them. Only
    # 'core', 'build' and 'user' ever carry emitted code. The stdlib modules have
    # no streams: their build facts are keyed by path in _MODULE_META and ordered
    # in MODULE_KEYS, both read from the manifests present (there is no central
    # module list, imports design §12 Q11; keys are paths, step 3-5).
    STREAMS = [
        'core',        # the file preamble: the stdlib #includes
        'testing',     # unused: the test runtime is Testing.yeet
        'build',       # Payload's data — always emitted, populated by yeetc
        'user',        # user class definitions + main()
    ]

    def __init__(self):
        # ── Multi-stream output ──────────────────────────────────────────
        # Each key maps to a list of lines for that stream's C++ source.
        # self._active_stream is the key currently being written to.
        # All emit/blank helpers write to self.outputs[self._active_stream].
        # The legacy self.output property is a view of the active stream so
        # that the two temporary-buffer swap patterns (closure / match inline)
        # continue to work without changes.
        self.outputs: Dict[str, List[str]] = {k: [] for k in self.STREAMS}
        self._active_stream: str = 'core'

        self.indent_level = 0
        self.declared_vars: Dict[str, Set[str]] = {}

        # When True, the testing runtime (YeetTest / YeetTestRunner / result types)
        # is provided by compiled-in Yeet source (Testing.yeet) instead of being
        # emitted as C++ by emit_module_testing. Also suppresses the auto test-main
        # and the per-suite _run_all_tests generation, since the generated Yeet
        # runner drives the suites explicitly. Set by yeetc.py for --pure-test-runtime.
        self.pure_test_runtime = False
        self.scope_stack: List[str] = ["global"]
        # ADV-§7 High (release perf): in release builds we omit the per-method
        # _YeetFrameGuard and the per-statement `_yeet_line = N;` store. Those cost
        # ~16 ns per call and, crucially, their side effects block inlining — so
        # method-heavy code ran 10×+ slower than the equivalent hand-written C++
        # (50M calls: 789 ms vs ~0 ms). The `// yeet:N` source-map comment is kept
        # (it is a comment, so it is free and still maps compile errors). Debug
        # builds keep full instrumentation; `_force_traces` (the `--traces` flag)
        # keeps it in release too, for when crash frame lists are needed.
        self._release_build: bool = False
        self._force_traces: bool = False
        # (debugger D1) emit `// yeet:end` after each statement so line_directives.apply()
        # can turn the `// yeet:N` markers into real `#line` directives. Off by default:
        # yeetc turns it on for a debug build that goes to the C++ compiler.
        self._line_directives: bool = False
        self.current_class: Optional[str] = None
        self.current_method_is_class_method: bool = False
        self.current_return_type: Optional[TypeAnnotation] = None
        self.build_constants: Dict[str, str] = {}   # populated by yeetc before generate()
        self.build_assets: Dict[str, str] = {}       # embedded asset files ([Payload file:])
        self.build_project_root: str = ''            # project root for resolving file: paths
        self.classes: Dict[str, ClassDecl] = {}
        self.structs: Dict[str, object] = {}  # placeholder for struct type tracking
        self.enums: Dict[str, EnumDecl] = {}
        self.protocols: Dict[str, ProtocolDecl] = {}
        # Extension methods (`extend` blocks). Keyed (namespace, target,
        # selector_key) -> MethodDecl: two modules may add one selector to one
        # type (imports D10, step 3-7b). _extension_targets preserves per-type
        # declaration order for emission, by (namespace, target); _ext_by_method
        # maps a MethodDecl (the receiver pass's attribution) to its `extend`
        # block. _ext_self / _ext_self_type carry the `self` binding while an
        # extension body is being emitted (None elsewhere). _current_decl is
        # the declaration whose code is being emitted (a class, an enum, an
        # `extend` block): its module and its file's `Type+` entries pick among
        # several modules' extensions for a send the receiver pass didn't type.
        self._extensions: Dict = {}
        self._extension_targets: Dict = {}
        # target type -> protocols that `extend` blocks claim for it (assignability: a
        # class or native type conforms to a protocol through its extensions too).
        self._ext_protocols: Dict[str, set] = {}
        self._ext_by_method: Dict = {}
        self._ext_self: Optional[str] = None
        # closures as objects: (element type, is_typed) of the receiver array
        # while `self` is that array inside a HOF body (gen_callback_object, bound mode)
        self._ext_self_array_elem = None
        self._ext_self_type: Optional[str] = None
        self._current_decl = None
        self._value_type_bindings: set = set()
        self._exception_classes: set = set()
        # Type tracking: maps variable name -> Yeet type name (String, Int, Map, Set, Array, etc.)
        self._var_types: Dict[str, str] = {}
        # Nullability tracking (null_safety design B-1): variable name -> True when
        # the binding may hold null HERE — a local/param declared `T?`, or one
        # initialised from a guard-send/dot result (`[?…]` / `.?`, which short-
        # circuits to null). Kept in lockstep with _var_types (set at every
        # declaration/param registration, cleared/snapshot/restored alongside it)
        # so a nullable name never leaks across method or file boundaries.
        self._var_nullable: Dict[str, bool] = {}
        # null_safety B-2: names PROVEN non-null at the current program point by a
        # flow guard — inside `if (x != null) {…}`, after `if (x == null) return;`,
        # or after `guard (x != null) else {…}`. Block-local (snapshot/restored at
        # every block boundary); overrides _var_nullable for an identifier so a
        # correctly-guarded use is not flagged. Not whole-program analysis — just
        # the null-guard idioms, which the send/param checks would otherwise
        # reject on safe code.
        self._narrowed_nonnull: set = set()
        # null_safety (follow-up 4): bindings whose C++ storage is a VALUE optional
        # (`String? s`, `Int? n`, an optional enum): ::std::optional<T>, not a
        # shared_ptr. Such a binding compares to null as `.has_value()` and, once
        # narrowed non-null, reads as `(*s)` so it has the value type's C++ type.
        self._value_opt_storage: set = set()
        # null_safety B-2 enforcement (native `T?` returns must be guarded before
        # use; nullable args rejected at non-null params). ON by default now that
        # the repo is migrated (handoff rev2 §7). Escape hatch: YEET_STRICT_NULL=0
        # reverts to B-1-only (explicit `[?…]`/`.?` and `T?` bindings), which is
        # always enforced regardless of this flag.
        self._strict_null: bool = _own_os.environ.get('YEET_STRICT_NULL', '1') != '0'
        # Strict catch (C05.1 un-ignorability): a `catch` with an EMPTY body compiles
        # to "the error vanished" — nothing ran, nothing was recorded. That is a
        # compile error by default: a catch has a consequence (any statement counts;
        # the body need not mention the error). There is deliberately no in-source
        # "ignore" marker — the opt-out is a build decision, YEET_STRICT_CATCH=0
        # (also false/no/off), same shape as YEET_STRICT_NULL / YEET_STRICT_LANES.
        self._strict_catch: bool = _own_os.environ.get('YEET_STRICT_CATCH', '1').strip().lower() \
            not in ('0', 'false', 'no', 'off')
        # Element type tracking for typed arrays: maps variable name -> Yeet element type name
        # Populated when [Array initWithType:Foo] is assigned to a named variable.
        # Used by get: to emit a proper any_cast for user-class element types.
        self._array_elem_types: Dict[str, str] = {}
        # Tracks which array variables are ::std::vector<ConcreteType> (from initWithType
        # or string split/lines/words) vs ::std::vector<::std::any> (from append: on untyped
        # arrays, or returned from stdlib methods).  at:/get: skips any_cast for typed arrays.
        self._typed_arrays: set = set()
        # Value-type tracking for typed maps: variable name -> Yeet value type name
        # (B.5 / L3.7). Populated from a `Map#V` local, or `[Map initWithKeys:String
        # withValues:V]` bound to a name. Used by _infer_type so `[m get:k]` yields V
        # — a capturable local's type is then never unknown where a lane rule bites.
        self._map_value_types: Dict[str, str] = {}
        # (class, property) -> element type of untyped Array properties set
        # with [Array initWithType:T] (generate(); issue 2.21).
        self._prop_elem_types: Dict = {}
        # Hierarchy roots that must derive enable_shared_from_this (issue 2.23).
        self._esft_required: set = set()
        # Imported modules: the paths of the modules the program imports (Core,
        # which every program has, is not among them)
        self.imported_modules: set = set()
        # Headless build mode: when True, the program includes UI's headless
        # (Blend2D-only, offscreen-to-PNG) Window instead of the XCB one, so
        # UI programs can run and be snapshot-tested with no display/window —
        # a monolithic build emits that header, an SDK build links the
        # variant's library too (COMPILE_REUSE W3). Set by yeetc's --headless
        # flag and by `yeet test` for a UI-importing suite.
        self.headless: bool = False
        # Ownership analysis: maps "ClassName.propName" -> "weak" | "strong"
        # Populated by _analyse_ownership() before code generation begins.
        self._ownership: Dict[str, str] = {}
        # Notes emitted during ownership analysis (printed to stderr as compiler notes)
        self._ownership_notes: List[str] = []
        # Gap C — auditability. Per-edge decision reasons ("ClassName.prop" -> reason),
        # the reference edges discovered, and the cycles that could not be auto-resolved.
        self._ownership_reasons: Dict[str, str] = {}
        self._ref_edges: List[dict] = []
        self._unresolved_cycles: List[dict] = []
        # Set by yeetc's --cycle-report / --strict-cycles flags (auditing only).
        self.cycle_report: bool = False
        # Set by yeetc's --value-report flag: every declared Int / Float / Bool slot that
        # is carried as a ::Yeet::Core::Value (D2) is recorded once, by source position,
        # and listed per method at the end — the boxing counterpart of --cycle-report
        #_vr_method is the label of the method
        # being generated, set by _gen_method_original; None at class level.
        # `unchecked { }` nesting depth: > 0 routes Int `+ - *`, unary `-`, `<< >>` to the
        # wrapping helpers.
        self._unchecked_depth: int = 0
        # Tranche 1: the declared Int
        # locals of the method being generated that are carried as raw int64_t instead
        # of a Value — decided by scalar_escape.analyse_before_body at the top of the
        # method. {name: "Int"}; empty outside a method or with YEET_RAW_SCALARS=0 (the
        # kill switch: byte-identical output to before, and an escape hatch).
        self.raw_scalars: bool = _own_os.environ.get("YEET_RAW_SCALARS", "1") != "0"
        self._raw_locals: dict = {}
        self._raw_params: list = []
        self._float_value_params: list = []
        self._raw_props: set = set()
        self._method_slots: dict = {}
        self.value_report: bool = False
        self._value_sites: list = []
        self._value_seen: dict = {}
        self._vr_method = None
        self.strict_cycles: bool = False
        # Do (block) parameter tracking — set of param names in current method scope
        self._do_params: set = set()
        self._do_element_types: dict = {}
        # Thread context tracking for UI-safety checks.
        # 'ui'         — running on the UI thread (main, onClick, onKey, etc.)
        # 'background' — running off the UI thread (subscribeAsync closure body)
        # Checked in gen_message_send to reject UI-only calls from background contexts.
        self._thread_context: str = 'ui'

        # ── Bandolier: the module manifests (routing, types, build facts) ──
        import os as _bos, glob as _bglob
        from .bandolier import ManifestRegistry, inject_module_meta
        self._bandolier = ManifestRegistry()
        # the crossing set: roots recorded by the capture check as
        # each cross-lane closure is lowered; closed over property / return / parent types at
        # the end of generate(); reported by `yeet build --explain-lanes`.
        from .lanes import CrossingSet
        self._crossing = CrossingSet()
        # the two facts H6 joins at the end of generate: the lines of
        # the program's cross-lane bodies, and every `@blocking` member called from lane code
        # (main / a loop handler). Either alone is fine; together they are the error.
        self._cross_lane_body_lines = []
        self._blocking_sites = []
        # build warnings raised during codegen — (line, message, hint) —
        # printed once at the end of generate(), one line each, never an error.
        self._warnings = []
        self._warned_lines = set()
        # Subscription handles: a `Subscription` local that never escapes its method,
        # or a subscribe send whose result is discarded, ends the subscription at once (the bus
        # holds it weakly). {name: (line, kept)} for the method being generated.
        self._sub_locals = {}
        self._current_method_body = None
        # every cross-lane call site the compiler can
        # see, for `--explain-lanes`: the cost of the synchronous default is a round trip per site
        self._hop_sites = []
        # Every native module the platform HOSTS feeds one table: the stdlib's
        # manifests, each platform module's extern/ under platform/modules/, and
        # the legacy platform/extern while it still holds manifests. They are one
        # path, not two (platform modules design v0.1 §4.1, P5): all are built
        # into the SDK, so all enter _MODULE_META / MODULE_KEYS and
        # emit_platform_cmake / emit_app_cmake / _compile_monolithic treat hosted
        # and stdlib alike — a hosted module may depend on another hosted module
        # (Render → Bitmap, WebSocket → Sockets) and it links. inject_module_meta
        # (below) reads whatever the bandolier holds, so the manifests go in
        # first; the one list of hosted directories is platform_dirs (there is no
        # central module list — a manifest present is a module).
        for _pd, _porigin in _platform_dirs.platform_extern_dirs(_PLATFORM_DIR):
            _pmdir = _bos.path.join(_pd, 'manifests')
            if not _bos.path.isdir(_pmdir):
                continue
            for _pmp in sorted(_bglob.glob(_bos.path.join(_pmdir, '*.manifest.json'))):
                self._bandolier.load_file(_pmp)
        # The hosted modules' build facts (_MODULE_META -> the SDK CMakeLists and
        # the app's), keyed by path, and their order: Core, then every module
        # after the modules it depends on.
        self._MODULE_META = {}
        inject_module_meta(self._bandolier, self._MODULE_META)
        self.MODULE_KEYS = self._ordered_module_keys()

        # ── External (out-of-tree) modules ────────────────────────────────
        # A project's own extern/ and each vendored wad's extern/ — loaded by
        # load_wad_externs (builtin=False) once the resolver has found them, and
        # compiled straight into the program, never into the SDK. The platform's
        # own modules are hosted (above), not here: the builtin external path is
        # gone (platform modules design v0.1 P5).
        self._external_modules = []       # build metadata for out-of-tree (wad/project) modules
        self._extern_module_names = set() # collision guard across extern dirs

    def load_wad_externs(self, extern_dirs):
        """Native modules of the project's own extern/ (step 3-10) and of each
        wad's (<wad>/extern; step 1b-3c, L13), found by the resolver. Compiled
        straight into the app, never into the SDK."""
        self._wad_extern_dirs = [d for d in (extern_dirs or []) if isinstance(d, str)]   # macro_guard: their headers too
        for _d in extern_dirs or []:
            self._load_extern_dir(_d, builtin=False)

    def _load_extern_dir(self, extern_dir, builtin=False):
        """Load one extern/ directory (its manifests/*.manifest.json) into the
        external-module registry: routing/types via the bandolier, build metadata
        into self._external_modules. Used both for the built-in platform/extern
        dir and for each dependency wad's extern/ folder, so a native module is
        identical whether it ships built-in or inside a wad.

        A module is active because its manifest is present (imports design
        §12 Q11); there is no registry.json or enabled flag.

        A native module name may be provided by exactly one source; a second
        provider is a hard error rather than silent shadowing. Each entry records
        its `extern_dir` so the app build knows where the shim + headers live."""
        import os as _os, json as _json, sys as _sys, glob as _glob
        for _emp in sorted(_glob.glob(_os.path.join(extern_dir, 'manifests', '*.manifest.json'))):
            _em = {'name': _os.path.basename(_emp).split('.')[0]}
            _emf = _os.path.relpath(_emp, extern_dir)
            try:
                with open(_emp) as _mf:
                    _man = _json.load(_mf)
                # ADV-§6 Med: a consumed wad's manifest is untrusted and drives this
                # build's compiler/linker/CMake. The wad-check schema gate runs only
                # on the author's box, so validate the build-affecting fields here,
                # at consume time, before any of them reach a build command. Built-in
                # platform modules are trusted and skip this.
                if not builtin:
                    _modpaths.validate_native_manifest(_man)
                _name = _modpaths.manifest_key(_man)
                if _name in self._extern_module_names:
                    raise SystemExit(
                        "  \u2717 native module '%s' (from %s) is already provided "
                        "by another dependency \u2014 remove the duplicate."
                        % (_name, extern_dir))
                self._bandolier.load_file(_emp)
                _cpp = _man.get('cpp', {})
                self._external_modules.append({
                    'name':       _name,
                    'lib':        _cpp.get('lib'),
                    'header':     _cpp.get('header'),
                    'sources':    _cpp.get('sources', []),
                    # the manifest spells these out (contract 1.1:
                    # build.dependencies, build.system_libraries,
                    # build.native_dependency); this table keeps its short keys
                    'deps':       _man.get('build', {}).get('dependencies', []),
                    # validated by modpaths.resolved_system_libraries
                    'sys_libs':   _modpaths.resolved_system_libraries(_man.get('build', {})),
                    # Optional out-of-band native dependency (built conditionally,
                    # like the UI module's Blend2D/XCB gate).
                    'native_dep': _man.get('build', {}).get('native_dependency'),
                    # Where this module's shim (.h/.cpp) and manifests live: a wad's
                    # or the project's extern/, or platform/extern for the built-in dir.
                    'extern_dir': extern_dir,
                    # Built-in modules are compiled into the SDK by build-platform
                    # (link -l from the SDK); a wad's or the project's own are
                    # compiled straight into the app binary. See emit_app_cmake.
                    'builtin': builtin,
                })
                self._extern_module_names.add(_name)
            except SystemExit:
                raise
            except _modpaths.ManifestSecurityError as _e:
                # A hostile/malformed manifest must FAIL the build loudly, not be
                # silently skipped (which would merely drop the module).
                raise SystemExit(
                    "  ✗ native module '%s' (from %s): %s"
                    % (_em.get('name', '?'), _emf, _e))
            except Exception as _e:
                print("  \u26a0 extern module '%s': failed to load manifest '%s' "
                      "(%s); skipping." % (_em.get('name', '?'), _emf, _e),
                      file=_sys.stderr)
                continue

    # ------------------------------------------------------------------
    # Output helpers
    # ------------------------------------------------------------------

    @property
    def output(self) -> List[str]:
        """Return the active stream list.

        This property lets the two temporary-buffer swap patterns used by
        gen_closure_multi and gen_match_inline continue to work unchanged:
        they save/restore self.output by direct assignment, which goes
        through __setattr__ and updates _active_stream's list in place.
        """
        return self.outputs[self._active_stream]

    @output.setter
    def output(self, value: List[str]):
        """Allow direct assignment (used by closure/match inline temp buffers)."""
        self.outputs[self._active_stream] = value

    def set_stream(self, key: str):
        """Switch the active output stream to the given stream key."""
        if key not in self.outputs:
            raise KeyError(f"Unknown stream key: {key!r}")
        self._active_stream = key

    def emit(self, line: str = ""):
        indent = "    " * self.indent_level
        self.outputs[self._active_stream].append(f"{indent}{line}")

    def emit_raw(self, text: str):
        self.outputs[self._active_stream].append(text)

    def emit_marker(self, node):
        """Emit a runtime line tracker + source-map comment before a statement.

        Emits both:
          ::Yeet::Core::_yeet_line = N;   // updates the thread-local for crash reporting
          // yeet:N         // keeps the comment for compile-error mapping

        The _suppress_markers flag disables both (used in stdlib/closure codegen
        where we don't want spurious line tracking inside generated helpers).

        Returns True when a marker was emitted, so the caller can close the
        statement's region with emit_marker_end() (debugger D1).
        """
        if getattr(self, '_suppress_markers', False):
            return False
        if node and hasattr(node, 'line') and node.line:
            ind = '    ' * self.indent_level
            if self._traces_on():
                self.outputs[self._active_stream].append(
                    f"{ind}::Yeet::Core::_yeet_line = {node.line}; // yeet:{node.line}"
                )
            else:
                # Release: drop the runtime store (the optimisation blocker); keep
                # the comment so compile-error → yeet-line mapping still works.
                self.outputs[self._active_stream].append(f"{ind}// yeet:{node.line}")
            return True
        return False

    def emit_marker_end(self):
        """(debugger D1) Close the region the last emit_marker() opened.

        Emits a `// yeet:end` comment after a statement's C++, only when
        `_line_directives` is set (yeetc sets it for a debug build that will be
        compiled). line_directives.apply() reads the `// yeet:N` … `// yeet:end`
        pairs to place real `#line` directives: the lines between belong to Yeet
        line N, everything outside a pair is generated glue and stays attributed
        to the generated file. The sentinel is consumed there and never reaches
        g++. With the flag off (emit, check, release, every direct generate()
        caller) the output is byte-identical to what it was before D1.
        """
        if getattr(self, '_line_directives', False):
            ind = '    ' * self.indent_level
            self.outputs[self._active_stream].append(f"{ind}// yeet:end")

    def _traces_on(self) -> bool:
        """Whether to emit crash-trace instrumentation (frame guards + line stores)."""
        return self._force_traces or not getattr(self, '_release_build', False)

    def _paths(self):
        """The build's SourcePaths (srcpaths.py): the one installed by the driver,
        else a root-less one of this codegen's own (a bare CppCodeGen, as the unit
        tests make)."""
        installed = _srcpaths._current
        if installed is not None:
            return installed
        own = getattr(self, '_own_source_paths', None)
        if own is None:
            own = self._own_source_paths = _srcpaths.SourcePaths(
                project_root=getattr(self, 'build_project_root', '') or None)
        return own

    def _display_source_path(self, src) -> str:
        """The source path an OUTPUT carries — the generated C++ (`// yeetfile:`
        comments) and the binary (frame guards, the signal installer's file name):
        project-root-relative and `/`-separated, never absolute.  took the
        absolute path out of the binary (private build-machine detail in a shipped
        artifact); output determinism (C06.1) needs it out of every output, so the
        same project built at two locations produces the same bytes. One rule, in
        srcpaths.SourcePaths.shown()."""
        if not src:
            return src or ''
        return self._paths().shown(src)

    def _emit_file_marker(self):
        """Emit a source-file boundary marker for compile-error attribution.

        Parallels the per-statement `// yeet:N` line markers: in a combined
        build (e.g. `yeet test` merges many files into one C++ translation
        unit) this records which source file the following declaration came
        from, so compile errors map back to the correct file rather than always
        the first one. Driven by decl._source_file (set per file by the caller).
        """
        f = getattr(self, 'current_source_file', None)
        if f:
            self.emit_raw(f"// yeetfile:{self._display_source_path(f)}")

    def blank(self):
        self.outputs[self._active_stream].append("")

    def _enter_namespace(self, ns):
        """Open C++ namespace `ns` (`app`, `Alice::Charts`) for what follows,
        closing the one that's open if it's another (imports D13, step 3-6c)."""
        if getattr(self, '_open_namespace', None) == ns:
            return
        self._leave_namespace()
        self.emit(f"namespace {ns} {{")
        self._open_namespace = ns

    def _leave_namespace(self):
        """Close the namespace _enter_namespace opened, if any."""
        ns = getattr(self, '_open_namespace', None)
        if ns is not None:
            self.emit(f"}} // namespace {ns}")
            self._open_namespace = None

    def indent(self):
        self.indent_level += 1

    def dedent(self):
        self.indent_level -= 1

    # ── Modules, from the manifests (imports design §12 Q11, L2) ───────────
    # Every module-specific fact codegen needs — a module's headers, its build
    # variants, its dependencies — comes from its manifest (self._bandolier holds
    # them all: the stdlib's, platform/extern's, and each loaded wad's native
    # modules). A module's key is its path ('Yeet.Graphics.UI', imports step
    # 3-5), and codegen names modules only by path.

    @staticmethod
    def _order_key(path):
        """Modules are ordered dependencies first, ties broken by name (the
        path's last segment), then by path, so the order is stable."""
        return (path.rsplit('.', 1)[-1], path)

    def _module_deps(self, key):
        """Paths of the stdlib modules `key` depends on (build.dependencies names their
        libraries)."""
        by_lib = {m.get('lib'): k for k, m in self._MODULE_META.items() if m.get('lib')}
        return [by_lib[d] for d in self._MODULE_META.get(key, {}).get('deps', [])
                if d in by_lib and by_lib[d] != key]

    def _dep_closure(self, keys):
        """keys plus everything they depend on, transitively."""
        out, todo = set(), list(keys)
        while todo:
            k = todo.pop()
            if k in out:
                continue
            out.add(k)
            todo.extend(self._module_deps(k))
        return out

    def _deps_first(self, keys):
        """keys ordered so every module comes after the modules it depends on
        (ties broken by _order_key)."""
        keys = set(keys)
        seen, order = set(), []

        def visit(k):
            if k in seen:
                return
            seen.add(k)
            for d in sorted(self._module_deps(k), key=self._order_key):
                if d in keys:
                    visit(d)
            order.append(k)

        for k in sorted(keys, key=self._order_key):
            visit(k)
        return order

    def _ordered_module_keys(self):
        """The stdlib modules (paths): Core first, then each module after the
        modules it depends on."""
        core = [_modpaths.CORE] if _modpaths.CORE in self._MODULE_META else []
        return core + [k for k in self._deps_first(self._MODULE_META) if k != _modpaths.CORE]

    def _link_order(self, keys):
        """Static-library link order for `keys` (plus their dependencies): every
        library before the libraries it depends on — GNU ld resolves static
        archives left to right in a single pass."""
        return list(reversed(self._deps_first(self._dep_closure(keys))))

    # ── What a program links ─────────────────────────────────────────────────

    def _module_key(self, path):
        """The key of the module at `path` ('Yeet.Graphics.UI'), which is its
        path, or None when this platform build has no such module."""
        return path if path in self._bandolier.modules else None

    def links(self, path):
        """Whether the program imports the module at `path`."""
        return self._module_key(path) is not None and path in self.imported_modules

    def _links_bus(self):
        """Whether the program's generated main must set up and tear down the lane
        machinery the bus owns: the main-lane bind, the main lane's wake onto the loop,
        and at exit `main().drain()` + `ControlBus::shutdown()` (which joins the worker
        pool). True on a DIRECT import of Yeet.Foundation.ControlBus — or of
        Yeet.Foundation.Coordinator: a
        Coordinator submits its units through ControlBusImpl::offload and delivers its
        continuation on a lane, so a program importing only the Coordinator would otherwise
        get no main-lane wake, no exit drain, and a pool joined during static destruction."""
        return self.links("Yeet.Foundation.ControlBus") or self.links("Yeet.Foundation.Coordinator")

    def _has_serialized_class(self):
        """Whether the program declares a homed class of its own (D17: any user class not excluded)."""
        return any(self._is_homed_class(n) for n in self.classes)

    def _program_single_threaded(self):
        """ True when this program can have only ONE thread — no bus/Coordinator
        pool (_links_bus) and no reactor reached through the manifests (_drains_event_loop: Sockets,
        Timer, OS after:do:, UI). Then no lane is ever bound, no object is ever homed, and every
        trampoline is emitted as the direct call to its impl (codegen_classes). The same proof
        that turns off the H11 handle check (_homelane_checks_on)."""
        cached = getattr(self, '_single_threaded_cache', None)
        if cached is None:
            cached = self._single_threaded_cache = not (self._links_bus() or self._drains_event_loop())
        return cached

    def _uses_lanes(self):
        """Whether the generated main must bind the main lane, give it a wake onto the loop
        and drain it at exit — i.e. whether this program can have a SECOND lane at all: a
        bus/Coordinator program (_links_bus: the pool), or one that reaches the EventLoop (a
        reactor under YEET_LANES>1 — Sockets, Timer, UI). every class is homed, so
        "declares a homed class" is no longer the test: a compute-only program has one thread,
        leaves lane 0 unbound, its objects unhomed, and every trampoline on its inline fast path —
        byte-identical in behaviour to before. Found by the Relay demo: a Sockets+Timer
        program with a homed Hub lost every send when the gate keyed on the bus import alone."""
        return self._links_bus() or (self._drains_event_loop() and self._has_serialized_class())

    # ── Homelane H11: the home check on a `handle` ──
    def _homelane_checks_on(self):
        """Whether this program's sends to native `handle` types carry the H11 home check.
        Only a program that has lanes at all can be off-home: one that reaches the EventLoop
        (a reactor; YEET_LANES worker lanes) or binds the main lane (the bus / Coordinator pool,
        a serialized class). A compute-only program, or a CLI that reads stdin and never imports
        a reactor, has one thread and compiles byte-identical to before (C3: no cost on handles
        that cannot cross). Bundle 2's crossing-set inference narrows this further, to the handle
        TYPES that actually cross; until then every handle in a laned program is checked."""
        cached = getattr(self, '_homelane_checks_cache', None)
        if cached is None:
            cached = bool(self._drains_event_loop() or self._uses_lanes())
            self._homelane_checks_cache = cached
        return cached

    def _is_data_native(self, recv_type):
        """ a native `/// @lane data` type that is NOT on the `serialized`
        list (DataTree, Bitmap, RichText, …): an actor whose C++ knows nothing of lanes, so the
        compiler puts the hop at the call site.
        The UI widgets are not `data` (they are on the serialized list) but take the same call-site
        hop in a cross-lane body. MutableString left the serialized list  and is a
        `data` native like the rest (rt::Homed)."""
        reg = getattr(self, '_bandolier', None)
        if reg is None or not recv_type:
            return False
        base = recv_type.rstrip('?')
        if base in self.classes or self._is_serialized_type(base):
            return False
        return reg.lane_kind(base) == 'data'

    _TRIVIAL_ARG_NODES = ('IdentifierExpr', 'IntLiteral', 'FloatLiteral', 'StringLiteral',
                          'BoolLiteral', 'NullLiteral', 'SelfExpr', 'TypeRefExpr', 'ClosureExpr')

    def _lane_hop_args(self, msg, args):
        """ the arguments of a send that hops lanes (a call-site tell or
        ask) are evaluated on the CALLER, before the hop: a non-trivial argument expression (a
        nested send, an arithmetic expression, a construction) is bound to a local in a prelude and
        the body captures the local. Otherwise `[tree setInt:k value:[stats count]]` from a worker
        would run `[stats count]` inside the posted body — on the receiver's home lane, where it is
        a lane asking (H5) — instead of here. Returns (prelude, args)."""
        parts = [p for p in msg.parts if p.argument is not None]
        pre, out = [], []
        for i, a in enumerate(args):
            node = parts[i].argument if i < len(parts) else None
            if node is None or type(node).__name__ in self._TRIVIAL_ARG_NODES:
                out.append(a)
            else:
                pre.append(f"auto __yeet_a{i} = ::Yeet::Core::yeet_hop_bind({a});")   # a YeetStrArg view → owned std::string
                out.append(f"__yeet_a{i}")
        return (" ".join(pre) + (" " if pre else ""), out)

    def _adoptable_type(self, t):
        """(D19) a type whose unhomed instances are adopted by the receiving lane at a hop: a `data`
        native (rt::Homed) or a user `serialized` class.
        The graph walk for a user class's object fields is  (every class homed)."""
        t = (t or '').rstrip('?')
        if not t:
            return False
        if self._is_data_native(t):
            return True
        return self._is_homed_class(t)

    def _adopt_data_args(self, msg, args):
        """ the adoption lines a hop body runs first: every argument
        whose Yeet type is a `data` native is adopted by the receiving lane (rt::yeet_adopt_data —
        a no-op for a homed object). Returns one string of statements, possibly empty."""
        parts = [p for p in msg.parts if p.argument is not None]
        lines = []
        for i, a in enumerate(args):
            node = parts[i].argument if i < len(parts) else None
            if node is None:
                continue
            t = (self._infer_type(node) or '').rstrip('?')
            if self._adoptable_type(t):
                lines.append(f"::Yeet::Core::rt::yeet_adopt_data({a});")
        return (" ".join(lines) + " ") if lines else ""

    def _home_checked_recv(self, recv, recv_type, sel_key=None, prop=None, receiver_expr=None, display=None):
        """The receiver expression of a send / property read on a native type, wrapped in the H11
        home check when the type is a `handle` and the member is not `service`:

            ::Yeet::Core::rt::yeet_home_check(sock, "readLine", "Socket")->readLine()

        One load and one compare before the direct call; off-home is a LaneException naming the
        member, the home lane and the calling lane (never a race). Left alone: a type with no lane
        kind or another kind (`service`: any lane; `data`: the trampoline's business,;
        `record`: immutable), a `service` member override (§6.1 — Socket writeString:/close, the
        counters; a posting or locking member the C++ vouches for), a NativeHandle value form (no
        word to check — SerialPort), `self` / a static receiver, and any program with no lanes."""
        reg = getattr(self, '_bandolier', None)
        if reg is None or not recv_type:
            return recv
        base = recv_type.rstrip('?')
        # the native half: a send or property read on a
        # NULL native pointer (`ptr`-form manifest type — File, a Socket, a widget, a
        # DataTree) is `recv->m()` on nullptr: UB in release, a signal no `catch` sees in
        # debug. Null-check it at the site, like a program class, so it is a
        # NullReferenceException instead. `self` and a static receiver are never null; a
        # `value`/`ref`/`handle`-value receiver is not a pointer; Core's own value
        # collections (String/Array/Map/Set/Bytes) are not `ptr`-form. Done before the
        # home check, so the check reads: yeet_home_check(yeet_nn(recv, …), …)->m().
        _nt = reg.types.get(base) or {}
        if (_nt.get('form') == 'ptr'
                and base not in self.classes
                and not (receiver_expr is not None
                         and isinstance(receiver_expr, (SelfExpr, TypeRefExpr)))):
            # `display` (passed by the send site) already spells the selector with its
            # colons; fall back to prop / sel_key for the property path.
            _label = display if display else (('.' + prop) if prop else (sel_key or '').replace('_', ':'))
            recv = f'::Yeet::Core::yeet_nn({recv}, "{base.split("::")[-1]}", "{_label or base}")'
        if reg.lane_kind(base) != 'handle':
            return recv
        t = reg.types.get(base) or {}
        if t.get('form') != 'ptr':
            return recv
        if reg.is_service_member(base, sel_key, prop):
            return recv
        if receiver_expr is not None and isinstance(receiver_expr, (SelfExpr, TypeRefExpr)):
            return recv
        if not self._homelane_checks_on():
            return recv
        if display is None:
            display = ('.' + prop) if prop else (sel_key or '').replace('_', ':')
        return f'::Yeet::Core::rt::yeet_home_check({recv}, "{display}", "{base}")'

    def _manifest_deps(self, key):
        """Keys of the modules `key`'s manifest depends on (build.dependencies names libraries)."""
        by_lib = {(m.get('cpp') or {}).get('lib'): k for k, m in self._bandolier.modules.items()}
        m = self._bandolier.modules.get(key) or {}
        return [by_lib[d] for d in (m.get('build') or {}).get('dependencies', [])
                if d in by_lib and by_lib[d] != key]

    def _manifests_deps_first(self, keys):
        """`keys` ordered so each comes after the modules it depends on, directly
        or not (ties broken by _order_key, so the order is stable)."""
        keys, seen, order = set(keys), set(), []

        def visit(k):
            if k in seen:
                return
            seen.add(k)
            for d in sorted(self._manifest_deps(k), key=self._order_key):
                visit(d)
            if k in keys:
                order.append(k)

        for k in sorted(keys, key=self._order_key):
            visit(k)
        return order

    def _variant(self, key):
        """The build variant of module `key` this program uses: 'headless' for a
        headless build of a module that has one (UI), else None."""
        variants = ((self._bandolier.modules.get(key) or {}).get('cpp') or {}).get('variants') or {}
        return 'headless' if getattr(self, 'headless', False) and 'headless' in variants else None

    def _module_cpp(self, key, variant=None):
        """Module `key`'s manifest `cpp` block, with `variant`'s entries applied."""
        cpp = dict((self._bandolier.modules.get(key) or {}).get('cpp') or {})
        if variant:
            cpp.update((cpp.get('variants') or {}).get(variant) or {})
        return cpp

    def _program_modules(self):
        """The modules the program imports (paths), dependencies first; Core is
        not among them — every program has it."""
        return self._manifests_deps_first(
            k for k in self._bandolier.modules if k in self.imported_modules and k != _modpaths.CORE)

    def _program_headers(self):
        """The stdlib (and native module) headers the program includes: Core's,
        then each imported module's, dependencies first. Every header compiles
        on its own after Core's (contract R3), so a dependency that isn't
        imported needs no include. A headless program includes a module's
        headless variant's header (UI's) — in a monolithic build and in an SDK
        build alike, which links the variant's library (COMPILE_REUSE W3)."""
        out = [self._module_cpp(_modpaths.CORE).get('header')]
        for key in self._program_modules():
            header = self._module_cpp(key, self._variant(key)).get('header')
            if header and header not in out:
                out.append(header)
        # When the generated main drains the EventLoop, the runUntilEmpty() call needs
        # EventLoop's header. The program may reach EventLoop only through a link-only
        # dependency (e.g. Stream -> OS -> EventLoop) whose header does not include
        # eventloop.h, so include it explicitly here rather than relying on a dep's
        # header to pull it in. EventLoop depends only on Core, so appending keeps the
        # dependencies-first invariant.
        if self._drains_event_loop():
            ev = self._module_key('Yeet.Foundation.EventLoop')
            if ev is not None:
                evh = self._module_cpp(ev).get('header')
                if evh and evh not in out:
                    out.append(evh)
        return [h for h in out if h]

    def _link_meta(self, key):
        """(library, system libraries) of module `key` as this program links
        them in an SDK build: its variant's when the program uses one (UI's
        headless library links Blend2D and no XCB; a variant without sys_libs
        of its own inherits the module's, as emit_platform_cmake builds it),
        else the module's own (COMPILE_REUSE W3)."""
        meta = self._MODULE_META[key]
        variant = self._variant(key)
        var = (meta.get('variants') or {}).get(variant) if variant else None
        if var and var.get('lib'):
            return var['lib'], var.get('sys_libs', meta['sys_libs'])
        return meta['lib'], meta['sys_libs']

    def _program_preamble(self):
        """File-scope lines that the module variants a monolithic program uses
        need before any header (a variant's `preamble`)."""
        out = []
        for key in self._program_modules():
            variant = self._variant(key)
            if variant:
                out.extend(self._module_cpp(key, variant).get('preamble') or [])
        return out

    # ── Registry names in full (imports D13, step 3-6b) ─────────────────────
    # Generated code writes no `using namespace`: a type a manifest declares is
    # written with its module's namespace, ::Yeet::Graphics::UI::Label.

    # Core's exports that are C++ standard types, not classes of Core's.
    _BUILTIN_TYPES = frozenset({"Array", "Bool", "Float", "Int", "Map", "Set", "String"})
    # (N-3) selectors every program class answers without declaring them.
    _N3_UNIVERSAL = frozenset()

    def _registry_owners(self):
        """{name: module path} for every name a loaded manifest exports: the
        stdlib's, platform/extern's and the build's wad-native modules'."""
        mods = self._bandolier.modules
        cache = getattr(self, '_owners_cache', None)
        if cache is None or cache[0] != len(mods):
            owners = {}
            for path, m in mods.items():
                for name in m.get('exports') or []:
                    owners.setdefault(name, path)
            cache = self._owners_cache = (len(mods), owners)
        return cache[1]

    def _declares(self, name):
        """Whether the program itself declares a type named `name`: a class,
        protocol, enum or struct of the app's or a wad's (whose names carry
        their module, `::app::Label`; imports D13, step 3-6c) or one of
        Yeet.Testing's. A class named like one of Core's runtime classes isn't
        emitted (gen_class skips it), so it isn't the program's."""
        if name in self.RUNTIME_EXCEPTION_CLASSES or name in ("YTObject", "Equatable", "Console"):
            return False
        return (name in self.classes or name in self.protocols or name in self.enums
                or name in getattr(self, 'structs', {}))

    def _decl_namespace(self, decl):
        """The C++ namespace a class, enum or protocol of the program is
        emitted in: its module's (imports D13, step 3-6c)."""
        return (getattr(decl, '_cpp_ns', None) or _qualify.namespace_of(decl.name)
                or _qualify.APP)

    # A registry type whose C++ class has another name than its Yeet one.
    _CPP_CLASS = {"UIContainer": "UIContainerBase"}

    def _base_cpp(self, name):
        """The C++ base class that the Yeet superclass or protocol `name` gives
        a class: the program's own type with its module, a registry type in
        full (UIContainer's class is UIContainerBase)."""
        if self._declares(name):
            return self._cpp_name(name)
        cpp = self._CPP_CLASS.get(name)
        if cpp:
            owner = self._registry_owners().get(name)
            return f"::{owner.replace('.', '::')}::{cpp}" if owner else cpp
        return self._cpp_name(name)

    def _cpp_name(self, name):
        """How generated code spells the type `name`: with its module's
        namespace. A registry type in full (`::Yeet::Graphics::UI::Label`;
        imports D13); a type the app or a wad declares already carries its
        module (`::app::Label`, step 3-6c); Yeet.Testing's classes keep their
        names and are in ::Yeet::Testing. A program's own type named like a
        registry type is its own (L1)."""
        if name in self._BUILTIN_TYPES or _qualify.is_qualified(name):
            return name
        if self._declares(name):
            decl = self.classes.get(name) or self.protocols.get(name) or self.enums.get(name)
            ns = getattr(decl, '_cpp_ns', None)
            return _qualify.qualified(ns, name) if ns else name
        owner = self._registry_owners().get(name)
        return f"::{owner.replace('.', '::')}::{name}" if owner else name

    def _drains_event_loop(self):
        """Whether the generated main drains the EventLoop after the program's
        main returns: the program imports EventLoop, or ANY imported module reaches
        it through the manifest dependency graph — transitively (L0.5). The former
        direct-dep-only check missed UI, whose manifest depends on Timer, which
        depends on EventLoop: a UI-only program never drained, so its sockets and
        BackgroundTimers never fired while the window was open."""
        ev = self._module_key('Yeet.Foundation.EventLoop')
        if ev is None:
            return False
        seen = set()
        stack = list(self.imported_modules)
        while stack:
            k = stack.pop()
            if k == ev:
                return True
            if k in seen:
                continue
            seen.add(k)
            for d in self._manifest_deps(k):
                if d not in seen:
                    stack.append(d)
        return False

    def result(self) -> str:
        """Concatenate the streams, in STREAMS order, into a single C++ source."""
        lines = []
        for key in self.STREAMS:
            stream = self.outputs[key]
            if stream:
                lines.extend(stream)
        return '\n'.join(lines)

    def result_for_stream(self, key: str) -> str:
        """Return the C++ source for a single module stream."""

    # ------------------------------------------------------------------
    # SDK platform build
    # ------------------------------------------------------------------

    # The stdlib modules' build facts, keyed by module path (imports step 3-5):
    #   lib        : the cmake target / .a filename (without lib prefix)
    #   sources    : the module's sources (cpp.sources)
    #   sys_libs   : extra system libraries needed when linking this module
    #   deps       : the yeet_* libraries this module depends on (build.dependencies)
    #   sys_headers: build.system_headers
    #   variants   : {name: {lib, sources, sys_libs}} (cpp.variants: UI's headless
    #                backend, a library of its own)
    # Filled from the manifests by inject_module_meta at construction; there is
    # no hardcoded entry. The output streams ('core', 'testing', 'build',
    # 'user') are not modules and have no entry.
    _MODULE_META = {}

    # Maps a sys-lib token (as it appears in a module's `sys_libs`) to its CMake
    # linkage. The SDK build and the app build use different forms for the same
    # token (the SDK treats curl/xcb/blend2d as optional via vars/genexprs; the
    # app links them directly), so each token carries `sdk_link`, `app_link`, and
    # an optional `app_find` (find_package/find_library line for the app build).
    # Unknown tokens fall through as a plain library name in both builds. New
    # sys-lib modules add one entry here instead of editing two cmake emitters.
    CMAKE_TOKENS = {
        'pthread':  dict(sdk_link='Threads::Threads',
                         app_link='Threads::Threads',
                         app_find='find_package(Threads REQUIRED)'),
        'curl':     dict(sdk_link='$<$<BOOL:${CURL_FOUND}>:CURL::libcurl>',
                         app_link='CURL::libcurl',
                         app_find='find_package(CURL)  # optional — required only if import HTTP'),
        'sqlite3':  dict(sdk_link='sqlite3',
                         app_link='sqlite3'),
        # A library that links Blend2D (UI and its headless variant) is built
        # only when Blend2D is found: `sdk_requires` gates it in the SDK's
        # CMakeLists, and `sdk_include` is its private include directory. The
        # app needs that directory too (`app_include`, found by `app_find`): UI's
        # header includes <blend2d/blend2d.h>, and with Blend2D installed the way
        # install_deps.sh does (/usr/local/include/blend2d/blend2d.h, the headers
        # nested under /usr/local/include/blend2d/blend2d/) that file's own
        # #include <blend2d/core/api.h> resolves only with
        # /usr/local/include/blend2d on the include path — which the monolithic
        # build adds (-I/usr/local/include/blend2d) and the SDK app build did not.
        'blend2d':  dict(sdk_link='${BLEND2D_LIB}',
                         app_link='blend2d',
                         app_find='find_path(BLEND2D_INCLUDE_DIR blend2d.h PATHS /usr/local/include/blend2d /usr/include/blend2d)',
                         app_include='${BLEND2D_INCLUDE_DIR}',
                         sdk_requires='BLEND2D_LIB AND BLEND2D_INCLUDE_DIR',
                         sdk_include='${BLEND2D_INCLUDE_DIR}',
                         sdk_note='needs Blend2D'),
        'xcb':      dict(sdk_link='${XCB_LIB}',
                         app_link='xcb'),
    }

    # STL headers needed by every module .cpp (emitted before its namespace)
    _COMMON_INCLUDES = [
        '#include <iostream>',
        '#include <string>',
        '#include <vector>',
        '#include <memory>',
        '#include <functional>',
        '#include <optional>',
        '#include <stdexcept>',
        '#include <cstdint>',
        '#include <algorithm>',
        '#include <sstream>',
        '#include <type_traits>',
        '#include <any>',
        '#include <typeinfo>',
        '#include <csignal>',
        '#include <unordered_map>',
        '#include <unordered_set>',
        '#include <cmath>',
        '#include <random>',
        '#include <fstream>',
        '#include <filesystem>',
        '#include <thread>',
        '#include <mutex>',
        '#include <condition_variable>',
        '#include <queue>',
        '#include <atomic>',
        '#include <climits>',
        '#include <cstring>',
        '#include <iomanip>',
        '#include <set>',
        '#include <regex>',
        '#include <chrono>',
        '#include <sys/socket.h>',
        '#include <sys/wait.h>',
        '#include <unistd.h>',
    ]







    def emit_platform_cmake(self, sdk_dir: str, only=None):
        """Write sdk_dir/CMakeLists.txt — builds all yeet_* static libraries, or with
        `only` (module paths) just those modules' (and their variants'): a module-scope
        platform build compiles the named
        modules against the active SDK's headers and libraries, which it copies in
        beside them, so the other modules are not targets at all."""
        import os

        lines = []
        lines.append('cmake_minimum_required(VERSION 3.16)')
        lines.append('')
        lines.append('# Optimised by default: the crypto module (PBKDF2/SHA-256) is hot, and an')
        lines.append('# unset build type means no -O flag at all (effectively -O0).')
        lines.append('if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)')
        lines.append('    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)')
        lines.append('endif()')
        lines.append('')
        lines.append('project(YeetSDK CXX)')
        lines.append('')
        lines.append('set(CMAKE_CXX_STANDARD 17)')
        lines.append('set(CMAKE_CXX_STANDARD_REQUIRED ON)')
        # ADV-§1/§2: Yeet Int overflow wraps (two\'s complement), never UB.
        lines.append('add_compile_options(-fwrapv)')
        lines.extend(_cmake_hardening_lines())
        lines.append('')
        lines.append('# ── Compiler cache (optional, auto-detected) ───────────────────')
        lines.append('# If ccache is on PATH, route compiles through it. This is a pure')
        lines.append('# speed-up with no behavioural change: ccache keys on the hash of the')
        lines.append('# *preprocessed* translation unit, so it recompiles when a source OR any')
        lines.append('# header it pulls in changes, and serves a byte-identical object')
        lines.append('# otherwise — including across fresh checkouts and CI runners, where')
        lines.append('# timestamp-based make incrementality is useless. Different flags (e.g.')
        lines.append('# an ASan build) hash to different entries, so builds never collide.')
        lines.append('# When ccache is absent, the launcher is left unset and the build runs')
        lines.append('# exactly as before, so this can never break a build.')
        lines.append('find_program(CCACHE_PROGRAM ccache)')
        lines.append('if(CCACHE_PROGRAM)')
        lines.append('    set(CMAKE_CXX_COMPILER_LAUNCHER "${CCACHE_PROGRAM}")')
        lines.append('    message(STATUS "ccache found (${CCACHE_PROGRAM}) - using it as the C++ compiler launcher")')
        lines.append('else()')
        lines.append('    message(STATUS "ccache not found - building without a compiler cache (install ccache to speed up rebuilds)")')
        lines.append('endif()')
        lines.append('')
        lines.append('# Install prefix: sdk_dir itself (lib/ and include/ go here)')
        lines.append('set(CMAKE_INSTALL_PREFIX "${CMAKE_CURRENT_SOURCE_DIR}")')
        lines.append('')
        lines.append('include_directories(${CMAKE_CURRENT_SOURCE_DIR}/include)')
        lines.append('include_directories(${CMAKE_CURRENT_SOURCE_DIR}/include/yeet)  # the modules\' headers')
        lines.append('')
        lines.append('# ── System libraries ───────────────────────────────────────────')
        lines.append('find_package(Threads REQUIRED)')
        lines.append('find_package(CURL)  # optional — required only if import HTTP')
        lines.append('find_library(XCB_LIB xcb)')
        lines.append('# Blend2D: the libraries that link it are built only when it is found')
        lines.append('find_path(BLEND2D_INCLUDE_DIR blend2d.h')
        lines.append('    PATHS /usr/local/include/blend2d /usr/include/blend2d)')
        lines.append('find_library(BLEND2D_LIB blend2d')
        lines.append('    PATHS /usr/local/lib /usr/lib)')
        lines.append('')
        lines.append('# ── One static library per module and per variant, from the manifests ──')
        lines.append('')

        install_targets = []
        for key in self.MODULE_KEYS:
            if only is not None and key not in only:
                continue
            meta = self._MODULE_META[key]
            builds = [(meta['lib'], meta['sources'], meta['sys_libs'], key)]
            for vname, var in sorted((meta.get('variants') or {}).items()):
                builds.append((var.get('lib'), var.get('sources') or [], var.get('sys_libs', meta['sys_libs']),
                               f'{key}, {vname}'))
            for lib, sources, slibs, what in builds:
                if not lib or not sources:
                    continue
                tokens = [self.CMAKE_TOKENS.get(sl, {}) for sl in slibs]
                gates = [t['sdk_requires'] for t in tokens if t.get('sdk_requires')]
                notes = [t['sdk_note'] for t in tokens if t.get('sdk_note')]
                private = [t['sdk_include'] for t in tokens if t.get('sdk_include')]
                lines.append(f'# {lib} ({what}' + ''.join(f'; {n}' for n in notes) + ')')
                if gates:
                    lines.append('if(' + ' AND '.join(gates) + ')')
                lines.append('add_library(' + lib + ' STATIC ' + ' '.join('src/' + x for x in sources) + ')')
                lines.append('target_include_directories(' + lib + ' PUBLIC')
                lines.append('    ${CMAKE_CURRENT_SOURCE_DIR}/include)')
                if private:
                    lines.append('target_include_directories(' + lib + ' PRIVATE')
                    for inc in private:
                        lines.append('    ' + inc)
                    lines.append(')')
                link_items = list(meta['deps'])
                for sl in slibs:
                    link_items.append(self.CMAKE_TOKENS.get(sl, {}).get('sdk_link', sl))
                if link_items:
                    lines.append('target_link_libraries(' + lib + ' PUBLIC')
                    for item in link_items:
                        lines.append('    ' + item)
                    lines.append(')')
                if gates:
                    lines.append('install(TARGETS ' + lib + ' ARCHIVE DESTINATION lib)')
                    lines.append('endif()')
                else:
                    install_targets.append(lib)
                lines.append('')

        # ── External (out-of-tree) module libraries ────────────────────
        for _ext in ([] if only is not None else getattr(self, '_external_modules', [])):
            _elib = _ext.get('lib'); _esrcs = _ext.get('sources') or []
            if not _elib or not _esrcs:
                continue
            _edeps = _ext.get('deps') or []
            _ndep = _ext.get('native_dep')

            if _ndep:
                # ── External module with an out-of-band native dependency ──────
                # Built only when the dependency is found (headers + prebuilt
                # library), skipped with a note otherwise — so `build-platform`
                # never fails just because an optional native lib isn't installed.
                # This mirrors the Blend2D availability gate of UI's libraries.
                _var  = _ndep.get('cmake_variable', _elib.upper())
                _hdr  = _ndep.get('probe_header', '')
                _ln   = _ndep.get('library_name', '')
                _env  = _ndep.get('environment_variable', '')
                _incv = _var + '_INCLUDE_DIR'
                _libv = _var + '_LIB'
                # Search the env-var location AND the default provisioning dir
                # (~/.config/yeet/deps/<name>), so a default `provision` install
                # is found even when the env var isn't set in this shell.
                _ndname = _ndep.get('name', _var.lower())
                _defbase = '$ENV{HOME}/.config/yeet/deps/' + _ndname
                _incpaths = ' '.join(p for p in [
                    (('$ENV{' + _env + '}/include') if _env else ''), _defbase + '/include'] if p)
                _libpaths = ' '.join(p for p in [
                    (('$ENV{' + _env + '}/lib') if _env else ''), _defbase + '/lib'] if p)
                lines.append('# ' + _elib + ' (external, optional native dep: ' + _ndname + ')')
                lines.append('find_path(' + _incv + ' ' + _hdr +
                             ((' PATHS ' + _incpaths) if _incpaths else '') + ')')
                lines.append('find_library(' + _libv + ' ' + _ln +
                             ((' PATHS ' + _libpaths) if _libpaths else '') + ')')
                lines.append('if(' + _incv + ' AND ' + _libv + ')')
                lines.append('add_library(' + _elib + ' STATIC src/' + _esrcs[0] + ')')
                for _s in _esrcs[1:]:
                    lines.append('target_sources(' + _elib + ' PRIVATE src/' + _s + ')')
                lines.append('target_include_directories(' + _elib + ' PUBLIC')
                lines.append('    ${CMAKE_CURRENT_SOURCE_DIR}/include)')
                lines.append('target_include_directories(' + _elib + ' PRIVATE')
                lines.append('    ${' + _incv + '})')
                # Link: module deps, then the native archive (optionally wrapped in
                # a link group so a single archive with internal cycles resolves),
                # then any extra system libs the dependency needs.
                lines.append('target_link_libraries(' + _elib + ' PUBLIC')
                for _d in _edeps:
                    lines.append('    ' + _d)
                if _ndep.get('link_group'):
                    lines.append('    -Wl,--start-group ${' + _libv + '} -Wl,--end-group')
                else:
                    lines.append('    ${' + _libv + '}')
                for _x in (_ndep.get('link_extra') or []):
                    lines.append('    ' + _x)
                lines.append(')')
                lines.append('install(TARGETS ' + _elib + ' ARCHIVE DESTINATION lib)')
                lines.append('message(STATUS "' + _elib + ': ' + _var.lower() +
                             ' found (${' + _libv + '}) - building ' + _elib + '")')
                lines.append('else()')
                _prov = _ndep.get('provision', '')
                _msg = (_elib + ': ' + _ndep.get('name', _var.lower()) +
                        ' not found - skipping this module.')
                if _prov:
                    _msg += ' Provision it (see ' + _prov + ')'
                    if _env:
                        _msg += ' and set ' + _env
                    _msg += '.'
                lines.append('message(STATUS "' + _msg + '")')
                lines.append('endif()')
                lines.append('')
            else:
                # ── Self-contained external module (no out-of-band dependency) ──
                lines.append('# ' + _elib + ' (external)')
                lines.append('add_library(' + _elib + ' STATIC src/' + _esrcs[0] + ')')
                for _s in _esrcs[1:]:
                    lines.append('target_sources(' + _elib + ' PRIVATE src/' + _s + ')')
                lines.append('target_include_directories(' + _elib + ' PUBLIC')
                lines.append('    ${CMAKE_CURRENT_SOURCE_DIR}/include)')
                if _edeps:
                    lines.append('target_link_libraries(' + _elib + ' PUBLIC')
                    for _d in _edeps:
                        lines.append('    ' + _d)
                    lines.append(')')
                lines.append('')

        lines.append('# ── Install targets ────────────────────────────────────────────')
        install_targets += [_ext['lib'] for _ext in
                            ([] if only is not None else getattr(self, '_external_modules', []))
                            if _ext.get('lib') and (_ext.get('sources') or [])
                            and not _ext.get('native_dep')]
        if install_targets:     # a module-scope build of one gated module (UI) may have none
            lines.append('install(TARGETS')
            for t in install_targets:
                lines.append('    ' + t)
            lines.append('    ARCHIVE DESTINATION lib)')
        lines.append('install(DIRECTORY include/ DESTINATION include)')

        cmake_path = os.path.join(sdk_dir, 'CMakeLists.txt')
        with open(cmake_path, 'w') as f:
            f.write('\n'.join(lines) + '\n')

    # ------------------------------------------------------------------
    # App build (step 4)
    # ------------------------------------------------------------------

    def generate_app_main(self) -> str:
        """Return the slim main.cpp for an SDK app build.

        Contains only:
          - the headers of Core and of each imported module (stdlib and native
            modules alike, from their manifests, dependencies first — the same
            list as the monolithic build, the headless variant's header for a
            headless program; see _program_headers)
          - Payload's data (Core declares Payload)
          - the user stream: forward decls, protocols, enums, classes, int main()

        It writes no `using namespace`: the stdlib's names are written in full
        (imports D13, step 3-6b).

        The stdlib implementation lives in the pre-built SDK libraries;
        this file has zero stdlib code.
        """
        lines = []
        lines.append('// main.cpp — generated by yeetc (SDK app build)')
        lines.append('// Do not edit — regenerated each compile.')
        lines.append('')
        # Headers live at sdk/include/yeet/ (a wad's native module: its extern dir).
        for header in self._program_headers():
            lines.append(f'#include "{header}"')
        lines.append('')
        # Payload's data — per-project compile-time constants (embedded assets,
        # yeet.json build section). Core declares Payload; its data is NOT in
        # the SDK, so every app defines it (with full names: generated code adds
        # nothing to ::Yeet, imports D13). The testing stream is unused (the test
        # runtime is Testing.yeet, compiled with the program).
        build_lines = self.outputs.get('testing', []) + self.outputs.get('build', [])
        if build_lines:
            lines.extend(l.rstrip() for l in build_lines)
            lines.append('')
        # User stream (forward decls + classes + int main()), without its
        # leading blank lines.
        user_lines = self.outputs['user']
        skip = 0
        for ul in user_lines:
            if not ul.strip():
                skip += 1
            else:
                break
        lines.extend(l.rstrip() for l in user_lines[skip:])
        return self._macro_guarded('\n'.join(lines) + '\n')

    def emit_app_cmake(self, app_dir: str, sdk_dir: str):
        """Write app_dir/CMakeLists.txt linking against pre-built SDK libs.

        Links the SDK targets of the modules the app imports and of everything
        they depend on (their manifests' build.dependencies), plus yeet_core. A headless
        program links a module's headless variant's library in place of the
        module's, with the variant's system libraries (UI: Blend2D, no XCB;
        COMPILE_REUSE W3) — see _link_meta.
        """
        import os

        app_name = os.path.basename(app_dir.rstrip('/\\')) or 'yeet_app'

        # Collect the set of SDK targets this app needs: Core, and each imported
        # stdlib module (_MODULE_META is keyed by path, like imported_modules).
        needed_keys = {k for k in self.imported_modules if k in self._MODULE_META}
        needed_keys.add(_modpaths.CORE)
        _lib_paths = {m.get('lib'): k for k, m in self._MODULE_META.items() if m.get('lib')}
        # External modules: link their lib first, and pull their stdlib deps into
        # the needed set so the external lib's references (Bytes, core, ...) resolve.
        _ext_link = []        # built-in extern libs -l from the SDK (compiled by build-platform)
        _wad_sources = []     # wad shim sources compiled straight into the app binary
        _wad_includes = []    # include dirs for those shims (+ native-dep headers)
        for _ext in getattr(self, '_external_modules', []):
            if _ext.get('name') in self.imported_modules and _ext.get('lib'):
                for _d in (_ext.get('deps') or []):
                    if _d in _lib_paths:
                        needed_keys.add(_lib_paths[_d])
                if _ext.get('builtin'):
                    _ext_link.append(_ext['lib'])
                else:
                    _edir = _ext.get('extern_dir', '')
                    for _s in (_ext.get('sources') or []):
                        _wad_sources.append(os.path.join(_edir, _s) if _edir else _s)
                    if _edir and _edir not in _wad_includes:
                        _wad_includes.append(_edir)

        # External modules with an out-of-band native dependency (a separately-built C library):
        # the app must also link the native archive (+ its extra system libs).
        # The app cannot build without it, so if it isn't found we fail with an
        # actionable message rather than a raw "cannot find -lyeet_xxx" error.
        _native_finds = []   # CMake lines: find_library + guard
        _native_link  = []   # link tokens appended after the module libs
        for _ext in getattr(self, '_external_modules', []):
            if _ext.get('name') in self.imported_modules and _ext.get('native_dep'):
                _nd   = _ext['native_dep']
                _var  = _nd.get('cmake_variable', (_ext.get('lib') or 'DEP').upper())
                _libv = _var + '_LIB'
                _ln   = _nd.get('library_name', '')
                _env  = _nd.get('environment_variable', '')
                # Search env-var location AND the default provisioning dir, so a
                # default install is found even without the env var set.
                _ndname = _nd.get('name', _var.lower())
                _defbase = '$ENV{HOME}/.config/yeet/deps/' + _ndname
                _libpaths = ' '.join(p for p in [
                    (('$ENV{' + _env + '}/lib') if _env else ''), _defbase + '/lib'] if p)
                _prov = _nd.get('provision', '')
                _native_finds.append('find_library(' + _libv + ' ' + _ln +
                                     ((' PATHS ' + _libpaths) if _libpaths else '') + ')')
                # A wad compiles its shim into the app, so the shim also needs the
                # native dependency's headers on the include path (built-in modules
                # already got them when build-platform compiled them into the SDK).
                if not _ext.get('builtin'):
                    _incv = _var + '_INCLUDE_DIR'
                    _ph = _nd.get('probe_header', '')
                    if _ph:
                        _incpaths = ' '.join(p for p in [
                            (('$ENV{' + _env + '}/include') if _env else ''),
                            _defbase + '/include'] if p)
                        _native_finds.append('find_path(' + _incv + ' ' + _ph +
                                             ((' PATHS ' + _incpaths) if _incpaths else '') + ')')
                        _wad_includes.append('${' + _incv + '}')
                _hint = ''
                if _prov:
                    _hint = 'Provision it (' + _prov + ')'
                    if _env:
                        _hint += ' and set ' + _env
                    _hint += ', then rebuild the SDK (yeet-platform test all, then install).'
                _native_finds.append('if(NOT ' + _libv + ')')
                _native_finds.append('    message(FATAL_ERROR "' + (_ext.get('name') or _var) +
                                     ' requires the ' + _nd.get('name', _var.lower()) +
                                     ' native library. ' + _hint + '")')
                _native_finds.append('endif()')
                if _nd.get('link_group'):
                    _native_link.append('-Wl,--start-group ${' + _libv + '} -Wl,--end-group')
                else:
                    _native_link.append('${' + _libv + '}')
                for _x in (_nd.get('link_extra') or []):
                    _native_link.append(_x)

        # Link order: the imported modules plus their transitive build.dependencies,
        # each library before the libraries it depends on. GNU ld processes
        # static libraries left-to-right in a single pass: a library's symbols
        # are only extracted if they satisfy a currently-unresolved reference, so
        # mysql must precede data (mysql needs DataTree::at). Derived from the
        # manifests' build.dependencies, not a hardcoded module list (§12 Q11).
        needed_keys = self._dep_closure(k for k in needed_keys if k in self._MODULE_META)
        ordered_targets = [self._link_meta(k)[0] for k in self._link_order(needed_keys)]

        lines = []
        lines.append('cmake_minimum_required(VERSION 3.16)')
        lines.append(f'project({app_name} CXX)')
        lines.append('')
        lines.append('set(CMAKE_CXX_STANDARD 17)')
        lines.append('set(CMAKE_CXX_STANDARD_REQUIRED ON)')
        # ADV-§1/§2: Yeet Int overflow wraps (two\'s complement), never UB.
        lines.append('add_compile_options(-fwrapv)')
        lines.extend(_cmake_hardening_lines())
        lines.append('')
        lines.append(f'set(YEET_SDK_DIR "{sdk_dir}")')
        lines.append('')
        lines.append('include_directories(${YEET_SDK_DIR}/include/yeet)  # the modules\' headers')
        lines.append('include_directories(${YEET_SDK_DIR}/include)        # yeet/<header>')
        lines.append('link_directories(${YEET_SDK_DIR}/lib)')
        # no run-time search path in the program: CMake
        # would otherwise record the SDK's lib directory as a RUNPATH — an absolute
        # path of the build machine in every binary, release included, and bytes that
        # differ with where the SDK is installed. The SDK's libraries are static, so
        # the path was never used at run time; system libraries are found by the
        # loader's own configuration.
        lines.append('set(CMAKE_SKIP_RPATH ON)')
        lines.append('')
        # System headers a needed module's public header pulls in (a token's
        # `app_include`, located by its `app_find`): emitted before the target so
        # the include directory applies to main.cpp. Blend2D, for UI (windowed
        # or headless).
        _finds = []            # system finders already emitted (deduped, in order)
        for k in self._link_order(needed_keys):
            for sl in self._link_meta(k)[1]:
                _tok = self.CMAKE_TOKENS.get(sl, {})
                if _tok.get('app_include'):
                    _f = _tok.get('app_find')
                    if _f and _f not in _finds:
                        _finds.append(_f)
                        lines.append(_f)
                    _inc = 'include_directories(' + _tok['app_include'] + ')'
                    if _inc not in lines:
                        lines.append(_inc)
        if _finds:
            lines.append('')
        for _nf in _native_finds:
            lines.append(_nf)
        if _native_finds:
            lines.append('')
        lines.append(f'add_executable({app_name} main.cpp)')
        # Wad extern modules: compile their shim(s) straight into the app binary
        # (they are not built into the SDK), with the shim's own dir and the native
        # dependency's headers on the include path.
        if _wad_sources:
            lines.append(f'target_sources({app_name} PRIVATE')
            for _s in _wad_sources:
                lines.append('    ' + _s)
            lines.append(')')
        if _wad_includes:
            lines.append(f'target_include_directories({app_name} PRIVATE')
            for _i in _wad_includes:
                lines.append('    ' + _i)
            lines.append(')')
        lines.append('')
        lines.append(f'target_link_libraries({app_name} PRIVATE')
        for t in _ext_link:
            lines.append(f'    {t}')
        for t in ordered_targets:
            lines.append(f'    {t}')
        # System libs — data-driven from each needed module's sys_libs (the
        # variant's for a module whose variant the program uses), mapped through
        # CMAKE_TOKENS. This replaces the old per-module hardcoded block: a
        # module's link libs now flow straight from its manifest with no
        # transpiler edit. Collected in link order and de-duplicated.
        app_tokens = []
        for k in self._link_order(needed_keys):
            for sl in self._link_meta(k)[1]:
                if sl not in app_tokens:
                    app_tokens.append(sl)
        for sl in app_tokens:
            lines.append('    ' + self.CMAKE_TOKENS.get(sl, {}).get('app_link', sl))
        # System libs required by imported external modules that have no native
        # archive of their own (a system library, e.g. a UI or device lib). Placed after the
        # module shim libs so the shim's references resolve into them. Modules
        # with a native_dep carry their extra libs in _native_link instead, so
        # they land *after* the native archive (correct static-link order).
        _ext_syslibs = []
        for _ext in getattr(self, '_external_modules', []):
            if _ext.get('name') in self.imported_modules and not _ext.get('native_dep'):
                for sl in (_ext.get('sys_libs') or []):
                    if sl not in _ext_syslibs:
                        _ext_syslibs.append(sl)
        for sl in _ext_syslibs:
            lines.append('    ' + self.CMAKE_TOKENS.get(sl, {}).get('app_link', sl))
        # Native archives for external modules with an out-of-band dependency,
        # linked after the module shim libs so the linker resolves the shim's
        # references into the native archive.
        for _nl in _native_link:
            lines.append('    ' + _nl)
        lines.append(')')
        lines.append('')
        # System finders for whichever tokens we referenced (deduped, in order;
        # the ones an `app_include` needed were emitted before the target).
        for sl in app_tokens:
            _f = self.CMAKE_TOKENS.get(sl, {}).get('app_find')
            if _f and _f not in _finds:
                _finds.append(_f)
                lines.append(_f)

        cmake_path = os.path.join(app_dir, 'CMakeLists.txt')
        os.makedirs(app_dir, exist_ok=True)
        with open(cmake_path, 'w') as f:
            f.write('\n'.join(lines) + '\n')

    # ------------------------------------------------------------------
    # Type mapping
    # ------------------------------------------------------------------

    def map_type(self, type_ann: TypeAnnotation, is_return=False, prop_name: str = None) -> str:
        """Convert a Yeet TypeAnnotation to the corresponding C++ type string."""
        return _types_module.map_type(self, type_ann, is_return, prop_name)

    def is_ref_type(self, type_name: str) -> bool:
        """Check if a type name refers to a reference type (class or protocol)."""
        return _types_module.is_ref_type(self, type_name)

    def receiver_form(self, type_name):
        """'ptr' (shared_ptr, `->`), 'value' (object, `.`) or None (unknown) for
        a Yeet type — the single `.`/`->` decision."""
        return _types_module.receiver_form(self, type_name)

    def _access_op(self, receiver, recv_type) -> str:
        """'.' or '->' for a member access on `receiver` of type `recv_type`."""
        return _access_op(self, receiver, recv_type)

    # Standard exception class names provided by the runtime
    RUNTIME_EXCEPTION_CLASSES = {
        "Exception", "GuardException", "IndexOutOfBoundsException",
        "NullReferenceException", "FileNotFoundException", "ParseException",
        "FilesystemException", "NetworkException", "HandleClosedException"
    }

    def _discover_exception_classes(self, program: Program):
        """Walk the AST to find all class names used in throw/catch contexts,
        plus classes that explicitly subclass Exception or another exception class."""
        # Start with runtime-provided exceptions
        self._exception_classes.update(self.RUNTIME_EXCEPTION_CLASSES)

        # Add classes that explicitly subclass an exception class
        # Iterate until no new ones are found (transitive closure)
        changed = True
        while changed:
            changed = False
            for decl in program.declarations:
                if isinstance(decl, ClassDecl) and decl.name not in self._exception_classes:
                    if decl.superclass and decl.superclass in self._exception_classes:
                        self._exception_classes.add(decl.name)
                        changed = True

        # Also scan throw/catch usage for classes without explicit superclass
        for decl in program.declarations:
            if isinstance(decl, ClassDecl):
                self._scan_stmts_for_exceptions(decl)

    def _closure_body_uses_self(self, nodes) -> bool:
        """True if the closure body references the enclosing object anywhere — a
        `self` (SelfExpr) or a `super` (SuperExpr), both of which lower through
        raw `this`. Used by gen_closure to auto-inject `this` for an in-frame
        closure, and (B.3 / L3.2) to REJECT a bare `self` in a closure that
        outlives the frame.

        The walk is generic over dataclass fields — like _closure_assigns_var —
        so no statement or expression form can silently hide a self-reference (the
        old hand-written node list missed TryCatch, InterpolatedString, array and
        datatree literals, ternaries, until/or-expressions: L3.3). It does NOT
        descend into a nested ClosureExpr, which carries its own capture list and
        its own enclosing-object handling."""
        found = [False]
        def _walk(n):
            if found[0] or n is None:
                return
            if isinstance(n, ClosureExpr):
                return  # nested closure: its own capture list / self handling
            if isinstance(n, (SelfExpr, SuperExpr)):
                found[0] = True
                return
            if isinstance(n, (list, tuple)):
                for x in n:
                    _walk(x)
                return
            flds = getattr(type(n), '__dataclass_fields__', None)
            if flds:
                for fname in flds:
                    _walk(getattr(n, fname, None))
        for n in nodes:
            _walk(n)
        return found[0]

    def _closure_assigns_var(self, nodes, name: str) -> bool:
        """True if the closure body directly REBINDS the bare variable `name`
        (an Assignment whose target is IdentifierExpr(name)).

        Used by gen_closure's `escaping` mode: a stored/escaping closure (a widget
        event handler, etc.) captures a variable it only READS by value, so the
        capture stays valid after the wiring frame returns. A variable the closure
        REASSIGNS must remain a by-reference capture, so the mutation is visible in
        the enclosing scope — the language's established capture semantics (see the
        onScroll WidgetStateTests, which assert on a value the handler assigns).

        Assigning a field (`obj.x = …`) or calling a mutating method is NOT a rebind
        of `name`: a by-value shared_ptr still shares the pointee, so that mutation
        remains visible. Only rebinding the variable itself matters here. Like
        _closure_body_uses_self, this does not descend into nested closures — they
        carry their own capture lists. The walk is generic over dataclass fields so
        it cannot silently miss a statement form (a miss would wrongly pick by value)."""
        found = [False]
        def _walk(n):
            if found[0] or n is None:
                return
            if isinstance(n, ClosureExpr):
                return  # nested closure: its own capture list
            if isinstance(n, Assignment):
                t = n.target
                if isinstance(t, IdentifierExpr) and t.name == name:
                    found[0] = True
                    return
                _walk(n.value)  # target isn't a bare rebind of `name`; still scan the value
                return
            if isinstance(n, VarDecl):
                # A bare reassignment (`x = v`) parses as a VarDecl with NO type
                # annotation — that rebinds an existing (captured) variable, so it
                # must stay by reference. A typed declaration (`Int x = v`) introduces
                # a NEW local that shadows the name; it does NOT rebind the capture,
                # so it must not force by reference.
                if n.name == name and getattr(n, 'type_annotation', None) is None:
                    found[0] = True
                    return
                _walk(n.value)
                return
            if isinstance(n, (list, tuple)):
                for x in n:
                    _walk(x)
                return
            flds = getattr(type(n), '__dataclass_fields__', None)
            if flds:
                for fname in flds:
                    _walk(getattr(n, fname, None))
        for n in nodes:
            _walk(n)
        return found[0]

    def _scan_stmts_for_exceptions(self, node):
        """Recursively scan for throw statements and catch clauses."""
        if isinstance(node, TryCatchStatement):
            for catch in node.catches:
                self._exception_classes.add(catch.exception_type)
            for s in node.try_body:
                self._scan_stmts_for_exceptions(s)
        elif isinstance(node, ThrowStatement):
            # throw [ClassName init...] — extract the class name
            if isinstance(node.value, MessageSend) and isinstance(node.value.receiver, TypeRefExpr):
                self._exception_classes.add(node.value.receiver.name)
        elif isinstance(node, ClassDecl):
            for member in node.members:
                self._scan_stmts_for_exceptions(member)
        elif isinstance(node, VisibilityBlock):
            for member in node.members:
                self._scan_stmts_for_exceptions(member)
        elif isinstance(node, (WeakBlock, StrongBlock)):
            for member in node.members:
                self._scan_stmts_for_exceptions(member)
        elif isinstance(node, MethodDecl) or isinstance(node, InitDecl):
            for s in node.body:
                self._scan_stmts_for_exceptions(s)
        elif isinstance(node, IfStatement):
            for s in node.body:
                self._scan_stmts_for_exceptions(s)
            for elif_ in node.else_ifs:
                for s in elif_.body:
                    self._scan_stmts_for_exceptions(s)
            if node.else_body:
                for s in node.else_body:
                    self._scan_stmts_for_exceptions(s)
        elif isinstance(node, GuardStatement):
            if node.throw_expr and isinstance(node.throw_expr, MessageSend):
                if isinstance(node.throw_expr.receiver, TypeRefExpr):
                    self._exception_classes.add(node.throw_expr.receiver.name)
            if node.cleanup:
                for s in node.cleanup:
                    self._scan_stmts_for_exceptions(s)
        elif isinstance(node, RepeatStatement):
            for s in node.body:
                self._scan_stmts_for_exceptions(s)
        elif isinstance(node, MatchStatement):
            for arm in node.arms:
                for s in arm.body:
                    self._scan_stmts_for_exceptions(s)

    # ------------------------------------------------------------------
    # Ownership graph analysis
    # ------------------------------------------------------------------

    def _collect_ownership_inputs(self, program: Program):
        """Extract the two inputs the ownership algorithm consumes from the AST:
        the explicit weak/strong annotations (top-level blocks) and the per-class
        property list (recursive). Shared by the native and Python backends so both
        see identical inputs. Classes and types go by their names, which carry
        their module (`::app::Node`; imports D13, step 3-7a), so two modules'
        classes of one name stay apart; the notes and --cycle-report give the
        Yeet names."""
        explicit: Dict[str, str] = {}  # "ClassName.propName" -> "weak" | "strong"
        for decl in program.declarations:
            if not isinstance(decl, ClassDecl):
                continue
            cls = decl.name
            for member in decl.members:
                if isinstance(member, WeakBlock):
                    for prop in member.members:
                        if isinstance(prop, PropertyDecl):
                            explicit[f"{cls}.{prop.name}"] = "weak"
                elif isinstance(member, StrongBlock):
                    for prop in member.members:
                        if isinstance(prop, PropertyDecl):
                            explicit[f"{cls}.{prop.name}"] = "strong"

        class_props: Dict[str, List] = {}
        for decl in program.declarations:
            if not isinstance(decl, ClassDecl):
                continue
            props = []
            for member in decl.members:
                self._collect_props(member, props)
            # An untyped Array property the class only ever sets to
            # [Array initWithType:T] holds T, so it's analysed as Array#T: a
            # class whose Array holds Strings owns no other class, and an
            # optional reference to it is no back-reference (issue 2.1).
            pet = getattr(self, '_prop_elem_types', None) or {}
            props = [(n, t, c, coll, elem or (pet.get((decl.name, n), "") if coll and t == "Array" else ""))
                     for (n, t, c, coll, elem) in props]
            class_props[decl.name] = props
        return class_props, explicit

    def _reset_ownership_state(self):
        self._ownership = {}
        self._ownership_notes = []
        self._ownership_reasons = {}
        self._ref_edges = []
        self._unresolved_cycles = []

    def _analyse_ownership(self, program: Program):
        """Dispatcher: prefer the native ownership binary, fall back to Python.

        Either backend populates the ownership state (decisions, reasons, notes,
        unresolved cycles, reference edges); diagnostics are printed once at the
        end so stderr is identical regardless of backend. On a native malfunction
        the Python analysis completes the work and the run is flagged to exit
        non-zero (see native_divergence.py; set YEET_PARSER_STRICT=0 to opt out). A
        missing binary silently uses Python."""
        binary = _ownership_binary_path()
        if binary is None:
            self._analyse_ownership_python(program)
        else:
            try:
                self._analyse_ownership_native(program, binary)
            except (_NativeOwnershipError, OSError, _own_subprocess.SubprocessError) as e:
                _ownership_announce(
                    f"native binary failed ({e}); python analysis completing the job")
                if _strict_signaling_enabled():
                    _flag_native_divergence(f"ownership analysis: {e}")
                self._reset_ownership_state()
                self._analyse_ownership_python(program)
        # The analysis keys classes by name with their module; what it tells the
        # user names them as Yeet code does (imports D13).
        self._ownership_notes = [_qualify.yeet_text(n) for n in self._ownership_notes]
        for c in self._unresolved_cycles:
            c["label"] = _qualify.yeet_text(c["label"])
        self._emit_ownership_diagnostics()

    def _analyse_ownership_python(self, program: Program):
        """
        Analyse inter-class references and determine which properties should use
        weak_ptr vs shared_ptr in the generated C++.

        Resolution order (highest priority first):
          1. Explicit weak { } / strong { } annotations in the Yeet source → always honoured
          2. Tier 1 auto-inference: collection asymmetry (no user message)
          3. Tier 2 auto-inference: const/mutable asymmetry (compiler note emitted)
          4. Tier 3: ambiguous mutual reference → warning, leave both strong

        Non-mutual references are always strong (no cycle possible).
        """
        class_props, explicit = self._collect_ownership_inputs(program)
        # §4.1 (adversarial handoff): the graph build, Tarjan SCC, cycle-break
        # tiers and legacy heuristic now live in ownership_analysis.analyse — a
        # pure function (data in, data out) that is unit-tested in isolation. This
        # method is the thin adapter: collect the AST inputs, run the analysis,
        # copy its results onto self for codegen and _emit_ownership_diagnostics.
        result = _ownership_analysis.analyse(class_props, explicit)
        self._ref_edges = result.ref_edges
        self._ownership = result.ownership
        self._ownership_reasons = result.reasons
        self._ownership_notes = result.notes
        self._unresolved_cycles = result.unresolved

    def _emit_ownership_diagnostics(self):
        """Print ownership notes and the aggregated unresolved-cycle warning to
        stderr. Called once by the dispatcher after either backend populates the
        state, so stderr output is identical regardless of which backend ran."""
        # Print any notes (successful auto-resolutions).
        if self._ownership_notes:
            for note in self._ownership_notes:
                if not self._sink_diag("note", "ownership", None, note, file=getattr(self, "yeet_source_file", None)):
                    print(note, file=_own_sys.stderr)

        # Gap C — aggregate every unresolved cycle into one report section, rather
        # than scattering easily-missed single-line warnings through the build.
        if self._unresolved_cycles and type(self).diagnostic_sink is not None:
            for c in self._unresolved_cycles:
                self._sink_diag("warning", "ownership", None, f"potential retain {c['label']}",
                                hint="annotate it with 'weak { }' (or 'strong { }' where it says so)",
                                file=getattr(self, "yeet_source_file", None))
        elif self._unresolved_cycles:
            n = len(self._unresolved_cycles)
            print(
                f"warning: {n} potential retain "
                f"cycle{'s' if n != 1 else ''} could not be auto-resolved; "
                f"annotate each with 'weak {{ }}' (or 'strong {{ }}' where it says so):",
                file=_own_sys.stderr,
            )
            for c in self._unresolved_cycles:
                print(f"  - {c['label']}", file=_own_sys.stderr)

    def _analyse_ownership_native(self, program: Program, binary):
        """Run the native ownership analyzer over a tab-separated digest of the
        class graph and populate ownership state from its JSON output.

        Raises _NativeOwnershipError if the binary's output is unusable (caller
        falls back to the Python analysis)."""
        class_props, explicit = self._collect_ownership_inputs(program)

        # Digest: one C line per class (declaration order), one P line per property
        # (collection order), one X line per explicit annotation. Names are
        # identifiers, so tabs/newlines never appear in fields.
        lines = []
        for class_name, props in class_props.items():
            lines.append(f"C\t{class_name}")
            for (prop_name, type_name, is_const, is_coll, elem) in props:
                # Column 5: 0 plain, 1 const, 2 readonly.
                lines.append("P\t%s\t%s\t%s\t%s\t%d\t%d" % (
                    class_name, prop_name, type_name or "", elem or "",
                    (2 if is_const == "readonly" else 1) if is_const else 0, 1 if is_coll else 0))
        for key, val in explicit.items():
            lines.append(f"X\t{key}\t{val}")

        tmp_path = None
        try:
            fd, tmp_path = _own_tempfile.mkstemp(suffix=".own", prefix="yeetown_")
            with _own_os.fdopen(fd, "w", encoding="utf-8") as fh:
                fh.write("\n".join(lines))
                if lines:
                    fh.write("\n")
            proc = _own_subprocess.run([str(binary), tmp_path], capture_output=True,
                                       timeout=_native_timeout())
        finally:
            if tmp_path is not None:
                try:
                    _own_os.unlink(tmp_path)
                except OSError:
                    pass

        if proc.returncode != 0:
            raise _NativeOwnershipError(f"exit code {proc.returncode}")
        out = proc.stdout.decode("utf-8", "surrogateescape").strip()
        if not out:
            raise _NativeOwnershipError("empty output")
        try:
            data = _own_json.loads(out)
        except ValueError as e:
            raise _NativeOwnershipError(f"invalid JSON: {e}")

        try:
            self._ownership = dict(data["ownership"])
            self._ownership_reasons = dict(data["reasons"])
            self._ownership_notes = list(data["notes"])
            self._unresolved_cycles = [
                {"nodes": list(c["nodes"]), "label": c["label"]}
                for c in data["unresolved"]
            ]
            self._ref_edges = [
                {"key": e["key"], "src": e["src"], "dst": e["dst"],
                 "prop": e["prop"], "kind": e["kind"],
                 "is_const": (e.get("fixed") or True) if e["is_const"] else False}
                for e in data["ref_edges"]
            ]
        except (KeyError, TypeError) as e:
            raise _NativeOwnershipError(f"malformed output: {e}")

    def record_value_site(self, type_ann, *, kind: str, label: str) -> None:
        """--value-report: one line per declared scalar slot that is a Value. Deduped by
        (file position, kind), because map_type is also called for queries
        (_has_value_storage and the like) on the same annotation."""
        # One entry per source annotation. The same annotation is mapped more than once
        # — the class prototype pass maps a parameter before the method body labels it —
        # so key on position only, and let the labelled record upgrade an unlabelled one.
        key = (getattr(type_ann, 'line', 0), getattr(type_ann, 'col', 0))
        if key in self._value_seen:
            prior = self._value_seen[key]
            if not prior["label"] and label:
                prior["kind"], prior["label"] = kind, label
                if self._vr_method:                   # the labelled pass knows the method; the prototype pass did not
                    prior["scope"] = self._vr_method
            return
        self._value_seen[key] = site = {
            "scope": self._vr_method or (self.current_class or "<top level>"),
            "kind": kind, "label": label,
            "type": type_ann.name + ("?" if getattr(type_ann, 'nullable', False) else ""),
            "line": getattr(type_ann, 'line', 0),
            # locals/params/returns get theirs from _annotate_value_sites per method
            "reason": "property — tranche 2" if kind == "property" else "—",
        }
        self._value_sites.append(site)

    def _begin_scalar_method(self, decl, params_ok: bool = False) -> dict:
        """At the top of a method / init body (params registered, body not yet
        generated): decide the tranche-1 slots once, keep them for the report, and set
        _raw_locals to the eligible scalar locals (sessions 2a/2b) and — when the caller
        says the body shape allows it (session 2c: methods, not inits) — the eligible
        parameters, which emit_raw_param_rebinds then rebinds. Returns the previous
        _raw_locals for the caller to restore."""
        prev = self._raw_locals
        self._method_slots = {}
        self._raw_locals = {}
        self._raw_params = []
        if self.raw_scalars or getattr(self, 'value_report', False):
            self._method_slots = _analyse_scalar_escape(self, decl)
        if self.raw_scalars:
            kinds = ("local", "param") if params_ok else ("local",)
            self._raw_locals = {n: s.type for n, s in self._method_slots.items()
                                if s.eligible and s.kind in kinds and s.type in RAW_CARRIERS}
            # Parameter SLOTS only — never by name: a `repeat n as k` index is an Int local
            # named k, and a non-scalar parameter k (zombie_town's `kills:(BrokerCounter)k`)
            # must not be rebound as one.
            self._raw_params = [n for n, sl in self._method_slots.items()
                                if sl.kind == "param" and n in self._raw_locals]
        # A Float parameter holds a Float whatever its carrier:
        # the raw rebind widens through yeet_arg_float; a Value-carried one (captured,
        # switch off, an init's) is widened in place at the top of the body.
        self._float_value_params = [
            p.name for p in (decl.params or ())
            if p.name and getattr(getattr(p, 'type_annotation', None), 'name', None) == "Float"
            and not getattr(p.type_annotation, 'nullable', False) and p.name not in self._raw_locals]
        return prev

    def emit_scalar_param_prologue(self) -> bool:
        """Session 2c. An eligible parameter keeps its `Value` in the signature — callers,
        virtual dispatch, protocols, the home-lane trampoline and the manifest boundary
        all see exactly what they saw — and is rebound to the raw carrier at the top of
        the body, in a block of its own so the raw name can shadow the parameter:

            void f(::Yeet::Core::Value n) {
                auto& __yeet_p_n = n;
                {
                    int64_t n = ::Yeet::Core::yeet_arg_int(__yeet_p_n);
                    … body …
                }
            }

        One unbox per call, which the body paid at its first use anyway; after it every
        use in the body is raw. Returns True when a block was opened (the caller closes
        it after the body)."""
        for name in self._float_value_params:
            self.emit(f"{name} = ::Yeet::Core::yeet_float_box({name});")
        if not self._raw_params:
            return False
        for name in self._raw_params:
            self.emit(f"auto& __yeet_p_{name} = {name};")
        self.emit("{")
        self.indent()
        for name in self._raw_params:
            ct, fn, _ = RAW_CARRIERS[self._raw_locals[name]]
            self.emit(f"{ct} {name} = ::Yeet::Core::{fn}(__yeet_p_{name});")
        return True

    def _raw_carrier(self, name: str):
        """(cpp_type, unbox_helper, zero) for a raw local, from its Yeet scalar type."""
        return RAW_CARRIERS[self._raw_locals[name]]

    def _decide_raw_properties(self) -> None:
        """. A declared non-nullable Int / Float / Bool property
        of a user class is carried raw: `int64_t n = 0;` instead of `Value n{0};`.
        Every read already took the member by value; writes go through yeet_arg_*
        (gen_assignment), so a Value RHS unboxes and an Int into a Float widens. The
        generated serializers / reflection / describe read the member generically.
        Not raw: class constants, computed properties, nullable types, properties of a
        class that redeclares an inherited name (one member, one type)."""
        self._raw_props = set()
        if not self.raw_scalars:
            return
        for cname, cdecl in self.classes.items():
            for m in _iter_property_decls(cdecl):
                if getattr(m, 'is_class_const', False):
                    continue
                ann = m.type_annotation
                if ann is None or getattr(ann, 'nullable', False) or getattr(ann, 'name', None) not in RAW_CARRIERS:
                    continue
                self._raw_props.add((cname, m.name))

    def _mark_value_site(self, type_ann, reason: str) -> None:
        """--value-report: set the reason on the site recorded for this annotation."""
        site = self._value_seen.get((getattr(type_ann, 'line', 0), getattr(type_ann, 'col', 0)))
        if site is not None:
            site["reason"] = reason

    def _prop_raw_carrier(self, class_name, prop_name):
        """(cpp_type, helper, zero) when `prop_name`, as reached through `class_name`
        (its own or an inherited member), is carried raw; else None."""
        cur, seen = class_name, set()
        while cur and cur in self.classes and cur not in seen:
            seen.add(cur)
            if (cur, prop_name) in self._raw_props:
                ptype = self._get_property_type(cur, prop_name)
                return RAW_CARRIERS.get((ptype or "").rstrip("?"))
            cur = self.classes[cur].superclass
        return None

    def _coerces_float_slot(self, name: str, ann=None) -> bool:
        """Session 2b: a store
        into a declared non-nullable Float local or parameter widens an Int RHS at the
        store, whatever the carrier. `ann` is the declaration's annotation when the
        name is not yet in _var_types (a VarDecl); `Float?` keeps its tag untouched."""
        if ann is not None:
            return getattr(ann, 'name', None) == "Float" and not getattr(ann, 'nullable', False)
        return self._var_types.get(name) == "Float" and not self._var_nullable.get(name, False)

    def _raw_wrap(self, name: str, val: str) -> str:
        """The RHS of a store into raw local `name`: through the slot's yeet_arg_* helper,
        which unboxes a Value, is the identity on a matching C++ scalar, and for a Float
        slot widens an Int (yeet_arg_float: `Float f = n` holds 3.0, not an Int 3)."""
        return f"::Yeet::Core::{self._raw_carrier(name)[1]}({val})"

    def _annotate_value_sites(self, decl) -> None:
        """Attach a tranche-1 reason (or raw-eligibility) to every local/param site this
        method recorded, add the implicit `repeat … as i` indexes, and mark returns as
        tranche 2. Called from _gen_method_original with the method's locals in scope."""
        slots = self._method_slots           # from _begin_scalar_method, same decision the emission used
        scope = self._vr_method
        seen_names = set()
        for site in self._value_sites:
            if site["scope"] != scope:
                continue
            if site["kind"] in ("local", "param"):
                name = site["label"].split(" ", 1)[1] if " " in site["label"] else site["label"]
                seen_names.add(name)
                if site["type"].endswith("?"):
                    site["reason"] = "nullable: the null needs the tag"
                elif name in slots:
                    slot = slots[name]
                    if slot.reason is not None:
                        site["reason"] = slot.reason
                    elif name in self._raw_locals:
                        site["reason"] = "RAW"                 # emitted as int64_t this build
                    else:
                        site["reason"] = None                  # eligible; emission is a later session
                else:
                    site["reason"] = "not analysed"
            elif site["kind"] == "return":
                site["reason"] = "RAW" if getattr(self, '_raw_return', None) else "return — not raw (override, protocol, native or nullable)"
        for name, slot in slots.items():
            if name not in seen_names and slot.kind == "local":   # a repeat index: no map_type call
                self._value_sites.append({"scope": scope, "kind": "local", "label": f"local {name} (repeat index)",
                                          "type": slot.type, "line": slot.line, "reason": slot.reason})

    def format_value_report(self) -> str:
        """Human-readable --value-report: declared scalar slots carried as Value, grouped
        by method, with a per-kind total. A declared scalar that is a Value pays a tag
        test and a 16-byte temporary per operation (bench/onevalue/scalar); this is the
        list a developer reads before deciding where that matters."""
        lines = ["── Declared scalars carried as Value (D2) ──"]
        if not self._value_sites:
            lines.append("  (none)")
            return "\n".join(lines)
        by_scope: dict = {}
        for s_ in self._value_sites:
            by_scope.setdefault(s_["scope"], []).append(s_)
        totals: dict = {}
        eligible = candidates = raw_now = 0
        for scope in sorted(by_scope):
            lines.append(f"  {scope}")
            for s_ in sorted(by_scope[scope], key=lambda r: (r["line"], r["kind"], r["label"])):
                totals[s_["kind"]] = totals.get(s_["kind"], 0) + 1
                where = f"line {s_['line']}" if s_["line"] else "—"
                reason = s_.get("reason", "—")
                if s_["kind"] in ("local", "param") and not s_["type"].endswith("?"):
                    candidates += 1
                    if reason is None or reason == "RAW":
                        eligible += 1
                        raw_now += (reason == "RAW")
                _carrier = RAW_CARRIERS.get(s_["type"].rstrip("?"), ("int64_t",))[0]
                verdict = "raw-eligible" if reason is None else (f"raw (emitted {_carrier})" if reason == "RAW" else reason)
                lines.append(f"    {s_['kind']:<9} {s_['label']:<28} {s_['type']:<7} {where:<9} {verdict}")
        lines.append("")
        lines.append("Totals: " + ", ".join(f"{k} {v}" for k, v in sorted(totals.items()))
                     + f"  ({len(self._value_sites)} slot(s))")
        lines.append(f"Tranche 1 (locals + parameters, non-nullable): {eligible} of {candidates} raw-eligible, "
                     f"{raw_now} emitted raw this build (sessions 2a-2c: Int, Float and Bool locals and parameters); the rest say why. "
                     "Returns and properties are tranche 2.")
        lines.append("Every one of these is a 16-byte tagged Value today: a tag test per use and a boxed")
        lines.append("temporary per arithmetic result. Typed collections (Array#Int) stay raw (D7).")
        return "\n".join(lines)

    def format_ownership_graph(self) -> str:
        """Render the full inferred ownership graph for --cycle-report: every
        reference edge, its strong/weak decision, and which rule decided it."""
        lines = ["── Inferred ownership graph ──"]
        if not self._ref_edges:
            lines.append("  (no inter-class reference edges)")
        _y = _qualify.yeet_text
        # A scalar edge from a class to itself that no rule decided is the lone
        # self-reference Step 5 leaves alone as a list spine (`Node? next`). That is a
        # self-loop in the graph — a 2-cycle through it (a.next = b; b.next = a) leaks —
        # so the report must not call it "no cycle".
        # The normal build stays silent about it on purpose (test_arc_cycles pins that);
        # --cycle-report is where the user has asked to see every edge.
        spines = []
        for e in sorted(self._ref_edges, key=lambda r: (r["src"], r["prop"])):
            decision = self._ownership.get(e["key"], "strong")
            is_spine = (e["kind"] == "scalar" and e["src"] == e["dst"]
                        and e["key"] not in self._ownership_reasons)
            if e["kind"] == "collection" and e["key"] not in self._ownership:
                reason = "owning collection"
            elif is_spine and decision == "strong":
                reason = "self-reference: assumed spine, not weakened"
                spines.append(e)
            else:
                reason = self._ownership_reasons.get(
                    e["key"], "default (no cycle)" if decision == "strong" else decision)
            const = (" " + (e["is_const"] if isinstance(e["is_const"], str) else "const")) if e["is_const"] else ""
            lines.append(
                f"  {_y(e['key'])} -> {_y(e['dst'])} [{e['kind']}{const}]"
                f"  => {decision}  ({_y(reason)})"
            )
        n = len(self._unresolved_cycles)
        lines.append("")
        lines.append(f"Unresolved cycles: {n}")
        for c in self._unresolved_cycles:
            lines.append(f"  - {c['label']}")
        if spines:
            lines.append("")
            lines.append(f"Self-references left strong (assumed spines): {len(spines)}")
            for e in spines:
                lines.append(
                    f"  - {_y(e['key'])}: fine for a chain (next/child); two objects "
                    f"pointing at each other through it will leak. "
                    f"Put it in 'weak {{ }}' if it is a back-reference.")
        return "\n".join(lines)

    def _collect_props(self, member, out: list):
        """Recursively collect (name, type_name, is_const, is_collection, element_type)."""
        if isinstance(member, PropertyDecl):
            ta = member.type_annotation
            type_name = ta.name if ta else None
            # Collection types: Array/Set (Map is excluded, as before).
            is_collection = type_name in ("Array", "Set")
            # element_type is "" for scalars and untyped collections; the element
            # class name for typed collections (Array#Animal). It is also set for
            # Do types, but those are never user classes so they form no edges.
            element_type = getattr(ta, "element_type", "") if ta else ""
            # a readonly reference is fixed for the instance's life, like
            # a const one — the same ownership edge (a const/readonly back-reference
            # is what the auto-weakening keys on).
            # The slot carries the keyword (or False) so notes can name it.
            fixed = "const" if member.is_const else ("readonly" if getattr(member, "is_readonly", False) else False)
            out.append((member.name, type_name, fixed, is_collection, element_type))
        elif isinstance(member, (VisibilityBlock, WeakBlock, StrongBlock)):
            for m in member.members:
                self._collect_props(m, out)

    def _prop_ownership(self, class_name: str, prop_name: str) -> str:
        """Return 'weak' or 'strong' for a given class property."""
        return self._ownership.get(f"{class_name}.{prop_name}", "strong")

    def _find_computed_property(self, type_name, prop_name):
        """Return the computed-property decl named `prop_name` declared on
        `type_name` or any of its Yeet superclasses, else None.

        Dot access on a computed property must route to the generated
        get_/set_ accessor rather than a (nonexistent) stored field. Walks the
        superclass chain so a computed property is found when accessed through a
        subclass — including developer subclasses of built-in widgets. Returns
        None for stdlib/native types (not in self.classes), leaving their access
        paths untouched. Uses name-based node checks so it carries no import
        dependency on the AST node classes."""
        seen = set()
        cur = type_name
        while cur and cur in self.classes and cur not in seen:
            seen.add(cur)
            for m in self.classes[cur].members:
                mt = type(m).__name__
                if mt == 'ComputedPropertyDecl' and getattr(m, 'name', None) == prop_name:
                    return m
                if mt == 'VisibilityBlock':
                    for mm in getattr(m, 'members', []):
                        if (type(mm).__name__ == 'ComputedPropertyDecl'
                                and getattr(mm, 'name', None) == prop_name):
                            return mm
            cur = self.classes[cur].superclass
        return None

    # ------------------------------------------------------------------
    # Top-level generation
    # ------------------------------------------------------------------

    def generate(self, program: Program) -> str:
        # Every type the app or a wad declares carries its module (imports D13,
        # step 3-6c): the resolver's flatten qualifies a build. A program that
        # didn't come through it (one file parsed on its own, as tests and tools
        # pass) is qualified here, as an app's.
        _qualify.qualify_program(program)

        # a class, enum or protocol name must be declared once. A
        # second declaration of the same name (a repeated `class A`, or an enum named
        # like a class) used to overwrite the registry silently, so its members were
        # dropped and a later send against it reported the misleading "'A' has no
        # method 'g'" at the CALL site. Reject it where it is declared instead, before
        # name resolution builds tables from it. (The allow-multiclass directive
        # governs how MANY types a file may hold, not whether a name may repeat.)
        _seen_types = {}   # name -> (kind, decl)
        for _decl in program.declarations:
            _kind = ("class" if isinstance(_decl, ClassDecl)
                     else "enum" if isinstance(_decl, EnumDecl)
                     else "protocol" if isinstance(_decl, ProtocolDecl) else None)
            if _kind is None:
                continue
            _prev = _seen_types.get(_decl.name)
            if _prev is not None and _prev[1] is not _decl:
                _pk, _pd = _prev
                _where = (f" (first declared as a {_pk} at line {getattr(_pd, 'line', 0)})"
                          if (getattr(_pd, 'line', 0) or 0) else f" (already declared as a {_pk})")
                raise CodeGenError(
                    f"'{_decl.name}' is declared more than once{_where}.",
                    getattr(_decl, 'line', 0) or 0, getattr(_decl, 'col', 0) or 0,
                    hint="each class, enum and protocol needs a distinct name; "
                         "rename or remove the duplicate declaration")
            _seen_types[_decl.name] = (_kind, _decl)

        # front-end checks that g++ otherwise caught with an opaque
        # message. A repeated enum case (`enum E { a a b }`) and two parameters with one
        # name (`add:(Int)a to:(Int)a`) both compiled to C++ that g++ rejected
        # ("redefinition"); name them in Yeet terms at their source instead.
        for _d in program.declarations:
            if isinstance(_d, EnumDecl):
                _seen_cases = set()
                for _c in _d.cases:
                    if _c.name in _seen_cases:
                        raise CodeGenError(
                            f"enum '{_d.name.split('::')[-1]}' has case '{_c.name}' more than once.",
                            getattr(_c, 'line', 0) or getattr(_d, 'line', 0) or 0,
                            getattr(_c, 'col', 0) or 0,
                            hint="each case of an enum needs a distinct name")
                    _seen_cases.add(_c.name)
        # a protocol in a program lists instance methods only (syntax
        # reference, Protocols). A `+` signature was parsed and then ignored, so a class
        # "conformed" without it. A module's interfaces/*.yeet keep `+`: they describe a
        # native surface for the contract tools, and are never compiled.
        for _d in program.declarations:
            if isinstance(_d, ProtocolDecl):
                for _m in _d.methods:
                    if getattr(_m, 'is_class_method', False):
                        _sel = "".join(s + ":" for s in _m.selector_parts) if _m.params else _m.selector_parts[0]
                        raise CodeGenError(
                            f"protocol '{_d.name.split('::')[-1]}' declares a class method '+{_sel}'; "
                            "a protocol lists instance methods only.",
                            getattr(_m, 'line', 0) or getattr(_d, 'line', 0) or 0,
                            getattr(_m, 'col', 0) or 0,
                            hint="declare it '- (…)' so conforming classes implement it, "
                                 "or put the class method on each class")
        # duplicate parameter names in any method/init, anywhere in the program
        def _l1_check_params(node, _seen_ids):
            if node is None or id(node) in _seen_ids:
                return
            _seen_ids.add(id(node))
            if isinstance(node, (MethodDecl, InitDecl)):
                _pseen = {}
                for _p in (getattr(node, 'params', None) or []):
                    _pn = getattr(_p, 'name', None)
                    if _pn and _pn in _pseen:
                        _sel = "".join(s + ":" for s in (getattr(node, 'selector_parts', None) or [])) or "this method"
                        raise CodeGenError(
                            f"parameter '{_pn}' is named twice in `{_sel}`.",
                            getattr(node, 'line', 0) or 0, getattr(node, 'col', 0) or 0,
                            hint="give each parameter a distinct name")
                    if _pn:
                        _pseen[_pn] = True
            if isinstance(node, (list, tuple)):
                for _x in node:
                    _l1_check_params(_x, _seen_ids)
            elif hasattr(node, "__dataclass_fields__"):
                for _f in node.__dataclass_fields__:
                    _l1_check_params(getattr(node, _f, None), _seen_ids)
        _l1_seen = set()
        for _d in program.declarations:
            _l1_check_params(_d, _l1_seen)

        # a C++ keyword as a class name, enum name or enum case
        # (`class union`, `enum Storage { static … auto default }`) compiled to C++ that
        # g++ rejected ("expected identifier"). Reject it in Yeet terms. Only true C++
        # keywords are flagged — never context-dependent macros/std types — so no valid
        # name is caught. (Renaming instead of rejecting is a possible later enhancement.)
        _L1_KW = _L1_KEYWORDS
        for _d in program.declarations:
            _kind = ("class" if isinstance(_d, ClassDecl)
                     else "enum" if isinstance(_d, EnumDecl)
                     else "protocol" if isinstance(_d, ProtocolDecl) else None)
            if _kind is None:
                continue
            _simple = (getattr(_d, "name", "") or "").split("::")[-1]
            if _simple in _L1_KW:
                raise CodeGenError(
                    f"'{_simple}' is a C++ keyword and cannot be used as a {_kind} name.",
                    getattr(_d, "line", 0) or 0, getattr(_d, "col", 0) or 0,
                    hint="rename the type (Yeet transpiles to C++, which reserves this word)")
            if isinstance(_d, EnumDecl):
                for _c in _d.cases:
                    if _c.name in _L1_KW:
                        raise CodeGenError(
                            f"enum case '{_c.name}' is a C++ keyword and cannot be used as a case name.",
                            getattr(_c, "line", 0) or getattr(_d, "line", 0) or 0,
                            getattr(_c, "col", 0) or 0,
                            hint="rename the case (Yeet transpiles to C++, which reserves this word)")

        # a `break`/`continue` inside a closure (which compiles to a C++
        # lambda) is illegal unless it sits inside a real loop WITHIN that closure —
        # `forEach:do:{ break; }` became a lambda with a bare `break` that g++ rejected
        # ("break statement not within loop or switch"). Reject it at the source.
        _L1_LOOPS = (RepeatStatement, UntilStatement)
        def _l1_escaping(node, in_loop, seen, out):
            if node is None or id(node) in seen:
                return
            seen.add(id(node))
            if isinstance(node, ClosureExpr):
                return   # a nested closure is checked on its own pass
            if not in_loop and isinstance(node, BreakStatement):
                out.append(("break", node)); return
            if not in_loop and isinstance(node, ContinueStatement):
                out.append(("continue", node)); return
            child_in_loop = in_loop or isinstance(node, _L1_LOOPS)
            if isinstance(node, (list, tuple)):
                for _x in node:
                    _l1_escaping(_x, in_loop, seen, out)
            elif hasattr(node, "__dataclass_fields__"):
                for _f in node.__dataclass_fields__:
                    _l1_escaping(getattr(node, _f, None), child_in_loop, seen, out)

        def _l1_collect_closures(node, seen, out):
            if node is None or id(node) in seen:
                return
            seen.add(id(node))
            if isinstance(node, ClosureExpr):
                out.append(node)
            if isinstance(node, (list, tuple)):
                for _x in node:
                    _l1_collect_closures(_x, seen, out)
            elif hasattr(node, "__dataclass_fields__"):
                for _f in node.__dataclass_fields__:
                    _l1_collect_closures(getattr(node, _f, None), seen, out)

        _l1_closures = []
        _l1_collect_closures(program.declarations, set(), _l1_closures)
        for _cl in _l1_closures:
            _esc = []
            _l1_escaping(getattr(_cl, "body", None), False, set(), _esc)
            if _esc:
                _kw, _n = _esc[0]
                raise CodeGenError(
                    f"`{_kw}` cannot leave a closure — a closure is a function, not a loop.",
                    getattr(_n, "line", 0) or getattr(_cl, "line", 0) or 0,
                    getattr(_n, "col", 0) or 0,
                    hint=f"use `{_kw}` only inside a loop; to stop iterating a forEach:, "
                         f"return early or filter the collection first")

        # A bare name that is no value in scope was read as a type (resolve_names,
        # after parsing). Now that every type of the build is known: one that names
        # no type at all is an undeclared value, and is judged as one.
        _resolve_names.settle(self, program)

        # The registry of this build, for the "has no method / property" hints (D6).
        from . import codegen_messages as _cm_hints
        _cm_hints._HINT_REGISTRY = getattr(self, "_bandolier", None)
        _cm_hints._QUERY_CODEGEN = self      # L2: which sends are side-effect-free queries

        # Locals, parameters and properties named like a C++ keyword or macro
        # (`short`, `long`, `default`, ...) are renamed `short_` (issue 2.10).
        _cpp_names.rename_cpp_keywords(program)

        # First pass: collect all type declarations
        for decl in program.declarations:
            if isinstance(decl, ClassDecl):
                self.classes[decl.name] = decl
            elif isinstance(decl, EnumDecl):
                self.enums[decl.name] = decl
            elif isinstance(decl, ProtocolDecl):
                self.protocols[decl.name] = decl

        # Collect + validate extension (`extend`) blocks now that all types,
        # classes and protocols are known.
        self._register_extensions(program)

        # Second pass: discover exception classes (used in throw/catch)
        self._discover_exception_classes(program)

        # A `const` of an immutable class is a class constant; decided
        # here, once every class is known and before any pass reads is_class_const.
        _promote_object_class_consts(self)

        # An untyped Array/Set/Map property its class only sets to a typed empty
        # collection is typed as that collection (issues 2.2, 2.21, 2.25); the
        # ownership analysis then sees its element type too (issue 2.1).
        self._type_inferred_collection_props()
        self._prop_elem_types = self._collect_property_elem_types()

        # Third pass: ownership graph analysis (determines weak vs strong properties)
        self._analyse_ownership(program)

        # Tranche 2b: which declared scalar properties are carried raw (decided for the
        # whole program before any body is emitted, since a method of one class may
        # write another class's property).
        self._decide_raw_properties()

        # Classes whose hierarchy root must derive enable_shared_from_this
        # because some instance method returns `self` (issue 2.23).
        self._esft_required = self._compute_esft_required()

        # Semantic validation: reject semantically-invalid programs here, in Yeet
        # source terms, before any C++ is emitted (so the user never sees a g++
        # diagnostic about the generated code).
        check_semantics(self, program)

        # Emit header (includes + namespace open + core stdlib + module stdlib).
        # emit_header() and emit_stdlib() manage their own stream switches.
        self.emit_header()

        # ── User code goes into the 'user' stream ──────────────────────
        self.set_stream('user')
        self.blank()

        # Each module's types are emitted in its namespace (imports D13, step
        # 3-6c): the app's or a script's in ::app, a wad's in its path's,
        # Yeet.Testing's in ::Yeet::Testing. A type is declared there under
        # its Yeet name and referred to in full everywhere (`::app::Label`).
        # Forward declarations, grouped by namespace (their order is free).
        _by_ns = {}
        for name, cdecl in self.classes.items():
            _by_ns.setdefault(self._decl_namespace(cdecl), []).append(name)
        for ns, names in _by_ns.items():
            self._enter_namespace(ns)
            for name in names:
                self.emit(f"class {_qualify.yeet_name(name)};")
        self._leave_namespace()
        self.blank()

        # every class `X` that has class methods gets two
        # generated companions, the metaclass `X_meta` and its singleton `X_class`. A
        # program type with one of those names (`class Node_meta` beside `class Node`)
        # was a "redefinition of 'Node_meta'" from g++.
        _declared_types = set(self.classes) | set(self.enums) | set(self.protocols)
        for name, cdecl in self.classes.items():
            for _suffix in ("_meta", "_class"):
                _clash = name + _suffix
                if _clash in _declared_types:
                    _d = self.classes.get(_clash) or self.enums.get(_clash) or self.protocols.get(_clash)
                    raise CodeGenError(
                        f"'{_clash}' cannot be a type name while '{name}' is one: the compiler "
                        f"generates a companion named {_clash} for class {name}. Rename one of them.",
                        getattr(_d, 'line', None), getattr(_d, 'col', None))

        # Metaclass forward declarations + extern singleton declarations.
        # Emitted up front so + method bodies anywhere can reference any
        # ClassName_class singleton regardless of class emission order.
        _meta_fwd = {}
        for name, cdecl in self.classes.items():
            if self._class_uses_metaclass(cdecl):
                _meta_fwd.setdefault(self._decl_namespace(cdecl), []).append(_qualify.yeet_name(name))
        if _meta_fwd:
            for ns, names in _meta_fwd.items():
                self._enter_namespace(ns)
                for name in names:
                    self.emit(f"class {name}_meta;")
                for name in names:
                    self.emit(f"extern {name}_meta* const {name}_class;")
            self._leave_namespace()
            self.blank()

        # Generate protocols
        for decl in program.declarations:
            if isinstance(decl, ProtocolDecl):
                self._enter_namespace(self._decl_namespace(decl))
                self.gen_protocol(decl)
                self.blank()
        self._leave_namespace()

        # Forward-declare extension free functions before any class bodies so
        # they can be called from classes, main, and one another. Each is
        # declared in its module's namespace (D13, step 3-7b).
        self._gen_extension_prototypes()

        # Generate enums
        for decl in program.declarations:
            if isinstance(decl, EnumDecl):
                self.current_source_file = getattr(decl, '_source_file', None) or getattr(self, 'yeet_source_file', None)
                self._current_decl = decl
                self._enter_namespace(self._decl_namespace(decl))
                self._emit_file_marker()
                self.gen_enum(decl)
                self.blank()
        self._leave_namespace()

        # Generate classes
        for decl in program.declarations:
            if isinstance(decl, ClassDecl):
                # Attribute this class's frames/bounds to its origin file
                # (set for include'd files; falls back to the entry file).
                self.current_source_file = getattr(decl, '_source_file', None) or getattr(self, 'yeet_source_file', None)
                self._current_decl = decl
                self._enter_namespace(self._decl_namespace(decl))
                self._emit_file_marker()
                self.gen_class(decl)
                self.blank()
        self._leave_namespace()
        self._current_decl = None

        # Method and constructor bodies, out of line, now that every class and
        # metaclass is complete (codegen_classes._begin_member).
        self.flush_deferred_definitions()

        # Emit extension methods (`extend` blocks) as free functions, after all
        # classes are defined so class receivers and inter-extension calls resolve.
        self._gen_extensions()

        # Generate main
        self.gen_main_if_needed(program)

        # (Homelane §5.1 C2) close the crossing set now that every capture has been seen
        self._crossing.close(self.classes)
        # a lane never blocks in a syscall when the program has
        # cross-lane bodies — checked here, once both halves of the program have been seen.
        self._check_blocking_sites()
        self._print_warnings()

        return self._macro_guarded(self.result(), program)

    def _macro_guarded(self, cpp, program=None):
        """: put away each header macro that one of the program's names
        collides with (macro_guard.py). A program with no such name comes back unchanged."""
        from . import macro_guard as _mg, platform_dirs as _pd
        if not _mg.enabled():
            return cpp
        dirs = [d for d, _origin in _pd.platform_extern_dirs()]
        dirs += [d for d in (getattr(self, "_wad_extern_dirs", None) or []) if isinstance(d, str)]
        dirs += [_own_os.path.join(_pd.PLATFORM, "vendor", "stb"), "/usr/local/include/blend2d"]
        if program is not None:
            self._macro_guard_program = program
        return _mg.guard(cpp, dirs, getattr(self, "_bandolier", None),
                         program=getattr(self, "_macro_guard_program", None), error=CodeGenError)

    def explain_lanes(self, program_name=None):
        """The `--explain-lanes` report (HOMELANE-design §11 row 2; the cross-lane call-site and
        H6 sections are )."""
        return "\n".join([self._crossing.explain(program_name), self.explain_hops(), self.explain_blocking()])

    # ── Cross-lane call sites ──────────────────────
    def _note_hop_site(self, recv_type, display, line, ctx, how):
        """Record a send or property access, inside a cross-lane body, to a receiver that lives on a
        lane — a synchronous call that is a round trip when the body is not on that lane. `how` is
        "trampoline" (a user class: the hop is in its generated method) or "call site"
        (rt::yeet_run_on emitted here). A `loop` body hops only under YEET_LANES>1."""
        self._hop_sites.append((recv_type, display, line, ctx, how))

    def _hop_ctx(self, ctx, receiver, recv_type):
        """The context a call site is reported under. A `data` native that the cross-lane body
        DECLARES itself (a DataTree it parses into, a MutableString it builds text in) is created
        on the body's thread: on a lane it is homed there, on the pool it is unhomed (the H1
        amendment) — either way the call runs in place. It becomes a round trip only once the
        body hands the object to another lane, so it is reported as its own kind and not as a
        round trip at every lane count."""
        name = getattr(receiver, 'name', None)
        if (name and type(receiver).__name__ == 'IdentifierExpr'
                and name in (getattr(self, '_closure_decls', None) or ())
                and self._is_data_native(recv_type)):
            return ctx + "-local"
        return ctx

    def explain_hops(self):
        if not self._hop_sites:
            return "Cross-lane calls from worker bodies: none."
        _own = "on an object this body creates: in place, a round trip only after the body hands it to another lane"
        _where = {"background": "a worker body (a round trip at every lane count)",
                  "loop": "a loop handler (a round trip under YEET_LANES>1, local at one lane)",
                  "background-local": f"a worker body, {_own}",
                  "loop-local": f"a loop handler, {_own}"}
        lines = [f"Cross-lane calls from worker bodies: {len(self._hop_sites)} — each is a synchronous round trip "
                 f"(tens of µs through the receiving lane's wake) when the body is not on the receiver's lane; "
                 f"YEET_LANE_STATS=1 counts them at exit"]
        for t, d, l, c, how in self._hop_sites:
            lines.append(f"  line {l}: [{t} {d}] from {_where.get(c, c)} ({how})")
        return "\n".join(lines)

    # ── Homelane H6 (HOMELANE-design §3.4; amendment D15: a performance warning) ──────────────
    def _note_cross_lane_body(self, closure):
        """Record that the program has a cross-lane body (a `background` or `loop` slot's closure,
        an Invocation `run`), with its line — H6's first half."""
        self._cross_lane_body_lines.append(getattr(closure, 'line', None))

    def _note_blocking_site(self, recv_type, display, line):
        """Record a call to a `/// @blocking` member from code that runs on a lane — `main` (the
        'ui' context) or a loop handler. A Coordinator unit is on the pool: blocking there blocks
        nobody. A `subscribe:…async:` body is recorded too: under YEET_LANES>1 it is a reactor lane."""
        if getattr(self, '_thread_context', 'ui') == 'background' and getattr(self, '_offload_body', False):
            return
        self._blocking_sites.append((recv_type, display, line, getattr(self, '_thread_context', 'ui')))

    def _check_blocking_sites(self):
        """H6, as the  has it (D15): a PERFORMANCE warning, never an error.
        A thread blocked in a syscall cannot serve its mailbox, so every synchronous call to one of
        its objects waits until the syscall returns. Reported here (one header, one line per site)
        and in `--explain-lanes`; YEET_H6=error keeps the strict form for a project that wants it."""
        if not self._blocking_sites or not self._cross_lane_body_lines:
            return
        import os as _os, sys as _sys
        body_line = next((l for l in self._cross_lane_body_lines if l), None)
        _where = {"ui": "the main lane", "loop": "a reactor lane (a loop handler)",
                  "background": "a `subscribe:…async:` body (a reactor lane under YEET_LANES>1)"}
        if _os.environ.get("YEET_H6", "").lower() == "error":
            recv_type, display, line, ctx = self._blocking_sites[0]
            raise CodeGenError(
                f"[{recv_type} {display}] blocks, and this call runs on {_where.get(ctx, 'a lane')} in a "
                f"program that has cross-lane bodies (one at line {body_line}): while it blocks, every "
                f"call to this lane's objects from another thread waits (HOMELANE H6, YEET_H6=error). "
                f"Move the blocking call into a Coordinator unit (on the pool), or use the event-driven form of the API.",
                line=line)
        n = len(self._blocking_sites)
        if type(self).diagnostic_sink is not None:
            for recv_type, display, line, ctx in self._blocking_sites:
                self._sink_diag("note", "lanes", line,
                                f"[{recv_type} {display}] blocks on {_where.get(ctx, 'a lane')} in a program with "
                                f"cross-lane bodies (one at line {body_line}): every call to this lane's objects "
                                f"from another thread waits while it blocks (HOMELANE H6)",
                                hint="a Coordinator unit is the usual fix; `--explain-lanes` lists them")
            return
        print(f"note: HOMELANE H6 — {n} blocking call{'s' if n != 1 else ''} on a lane in a program with "
              f"cross-lane bodies (one at line {body_line}). While a lane blocks in a syscall, every call to its "
              f"objects from another thread waits for it — a performance cost, not an error "
              f"(`--explain-lanes` lists them; a Coordinator unit is the usual fix):",
              file=_sys.stderr)
        for recv_type, display, line, ctx in self._blocking_sites:
            print(f"  line {line}: [{recv_type} {display}] on {_where.get(ctx, 'a lane')}", file=_sys.stderr)

    # ── build warnings ───────────────────────────────────────────────────────────
    def _warn(self, line, message, hint=""):
        """Record a build warning: printed once, at the end of generate(), never an error."""
        src = getattr(self, 'current_source_file', None) or getattr(self, 'yeet_source_file', '') or 'main.yeet'
        key = (src, line, message)
        if key in self._warned_lines:
            return
        self._warned_lines.add(key)
        self._warnings.append((src, line, message, hint))

    def _print_warnings(self):
        if not self._warnings:
            return
        import os as _os, sys as _sys
        for src, line, message, hint in sorted(self._warnings, key=lambda w: (w[0], w[1] or 0)):
            if self._sink_diag("warning", "compile", line, message, hint, file=src):
                continue
            try:
                disp = _os.path.relpath(src)
            except ValueError:
                disp = src
            where = f"{disp}:{line}" if line else disp
            tail = f" — {hint}" if hint else ""
            print(f"  warning: {where}: {message}{tail}", file=_sys.stderr)

    def _note_empty_closure(self, closure):
        """ a `do:{ }` with nothing in it compiles (the parser used to drop the part on
        the floor) but is almost always a stub someone forgot — say so."""
        if not getattr(closure, 'body', None):
            self._warn(getattr(closure, 'line', None), "empty closure body: `do:{ }` runs nothing",
                       "fill the body in, or drop the send if it is a leftover")

    def _note_subscription_decl(self, stmt, yeet_type):
        """ `Subscription s = [ControlBus subscribe…]` in a method body: remember the
        local; at the end of the method, one that never ESCAPED (passed as an argument, stored
        into a property, collection or another binding, returned, or captured by a closure) is
        warned about — the bus holds the handle weakly, so the subscription dies with the local.
        Reading it (`[s active]`, `[s deactivate]`) is not keeping it."""
        if (yeet_type or "").rstrip("?") != "Subscription" or self._current_method_body is None:
            return
        self._sub_locals[stmt.name] = (getattr(stmt, 'line', None), False)

    def _note_subscription_discarded(self, expr, yeet_type):
        """ a subscribe send used as a statement: the handle is discarded on the spot."""
        if (yeet_type or "").rstrip("?") != "Subscription":
            return
        sel = ":".join(p.selector for p in getattr(expr, 'parts', []) if p.selector)
        self._warn(getattr(expr, 'line', None),
                   f"the Subscription returned by [{sel}:] is discarded, so the subscription ends at once "
                   f"(the bus holds it weakly)",
                   "keep the handle in a property or a collection that outlives the publishes")

    def _subscription_keeps(self, name):
        """Mark `name` as kept (it escaped the method's frame)."""
        if name in self._sub_locals:
            line, _ = self._sub_locals[name]
            self._sub_locals[name] = (line, True)

    def _subscription_scan_kept(self, body):
        """Walk a method body once and mark every Subscription local that is KEPT: it appears
        anywhere inside a send's argument (so `@[sa, sb]` and `[k hold:s]` both count), inside the
        value of an assignment, a declaration or a return, or in a closure's capture list — or the
        method deactivates it itself (`[s deactivate]`: the author is managing its lifetime).
        Purely syntactic — no types needed beyond the names in _sub_locals. Returns (runs_loop,
        drives_bus): runs_loop when the body runs an event loop to the program's end (`[win run]`,
        `[loop run]`, `runUntilEmpty`) — a `main` that blocks there keeps its locals alive for the
        whole program; drives_bus when the method itself publishes or pumps the main lane — the
        handle's lifetime is the method's on purpose (a test, a synchronous round)."""
        if not self._sub_locals:
            return False
        import dataclasses as _dc
        names = set(self._sub_locals)
        runs_loop = [False]
        drives_bus = [False]
        def mark_all_in(e):
            # every Subscription name anywhere inside expression `e` is kept
            if e is None:
                return
            if isinstance(e, list):
                for x in e:
                    mark_all_in(x)
                return
            if not _dc.is_dataclass(e):
                return
            kind = type(e).__name__
            if kind == 'IdentifierExpr' and e.name in names:
                self._subscription_keeps(e.name)
            for f in _dc.fields(e):
                if f.name == 'receiver' and kind in ('MessageSend', 'DotAccess'):
                    continue                             # `[s active]` / `s.x` inside a value READS s, it does not keep it
                v = getattr(e, f.name, None)
                if isinstance(v, list) or _dc.is_dataclass(v):
                    mark_all_in(v)
        def walk(node):
            if node is None:
                return
            if isinstance(node, list):
                for n in node:
                    walk(n)
                return
            if not _dc.is_dataclass(node):
                return
            kind = type(node).__name__
            if kind == 'MessageSend':
                sels = [p.selector for p in node.parts if p.selector]
                recv = node.receiver
                if (sels == ['deactivate'] and type(recv).__name__ == 'IdentifierExpr' and recv.name in names):
                    self._subscription_keeps(recv.name)
                if sels in (['run'], ['runUntilEmpty']):
                    runs_loop[0] = True
                if sels in (['publish', 'payload'], ['pumpMainLaneMs'], ['drainMainLane']):
                    drives_bus[0] = True                 # the method delivers within its own lifetime
                for part in node.parts:
                    mark_all_in(part.argument)
            elif kind in ('Assignment', 'VarDecl', 'ReturnStatement'):
                mark_all_in(getattr(node, 'value', None))
            elif kind == 'ClosureExpr':
                for cap in getattr(node, 'captures', []) or []:
                    if getattr(cap, 'name', None) in names:
                        self._subscription_keeps(cap.name)
            for f in _dc.fields(node):
                v = getattr(node, f.name, None)
                if isinstance(v, list) or _dc.is_dataclass(v):
                    walk(v)
        walk(body)
        return runs_loop[0], drives_bus[0]

    def _finish_subscription_check(self):
        """Called as a method body ends: scan it for escapes, warn about the locals that never did."""
        if not self._sub_locals:
            self._current_method_body = None
            return
        runs_loop, drives_bus = self._subscription_scan_kept(self._current_method_body)
        scope = self.scope_stack[-1] if self.scope_stack else ""
        in_main = scope.endswith("::main") and self.current_method_is_class_method
        for name, (line, kept) in self._sub_locals.items():
            if in_main and runs_loop:
                break                                    # `main` blocks in the loop: its locals live as long as the program
            if drives_bus:
                break                                    # the method publishes / pumps itself: the handle's lifetime is the method's, on purpose
            if not kept:
                self._warn(line, f"`{name}` holds a Subscription that never leaves this method, so the "
                                 f"subscription ends when the method returns (the bus holds it weakly)",
                           "store it in a property or a collection that outlives the publishes; "
                           "if the method's own lifetime is intended, pass it to something or capture it")
        self._sub_locals = {}
        self._current_method_body = None

    def explain_blocking(self):
        """The H6 section of `--explain-lanes`: every `@blocking` call on a lane, or one line saying none."""
        if not self._blocking_sites:
            return "Blocking calls on a lane (H6): none."
        _where = {"ui": "main", "loop": "a loop handler", "background": "a subscribeAsync: body"}
        head = (f"Blocking calls on a lane (H6): {len(self._blocking_sites)}"
                + ("" if self._cross_lane_body_lines else " (no cross-lane body in this program, so free)"))
        return "\n".join([head] + [f"  line {l}: [{t} {d}] on {_where.get(c, 'a lane')}"
                                    for t, d, l, c in self._blocking_sites])

    def emit_header(self):
        return emit_header(self)


    def emit_stdlib(self):
        """Dispatch to per-module emit functions.

        The stdlib ships as static headers (the manifests name them; included
        by emit_header), so core/os/stream/.../theme and UI are NOT emitted inline.
        Only Payload's data (Core declares Payload) is emitted per program; the
        test runtime is Testing.yeet, compiled with the program.
        """
        self.emit_module_testing()
        self.emit_module_build()


    def emit_module_build(self):
        """Emit Payload's data — always, no import needed (Core declares Payload)."""
        return _modules_system.emit_module_build(self)


    def emit_module_testing(self):
        """Emit the Testing stdlib module: YeetTest base class + YeetTestRunner."""
        return _modules_system.emit_module_testing(self)












    # ------------------------------------------------------------------
    # Protocol
    # ------------------------------------------------------------------


    def gen_protocol(self, decl: ProtocolDecl):
        return gen_protocol(self, decl)


    # ------------------------------------------------------------------
    # Enum
    # ------------------------------------------------------------------

    def gen_enum(self, decl: EnumDecl):
        return gen_enum(self, decl)


    # ------------------------------------------------------------------
    # Class
    # ------------------------------------------------------------------

    def _self_shared_ok(self) -> bool:
        """True when `self` in the current method can be handed out as a
        shared_ptr via shared_from_this(): an instance method of a program
        class (not an exception, whose objects are values) with a class return
        type."""
        cls = self.current_class
        if (not cls or cls not in self.classes or self.current_method_is_class_method
                or getattr(self, '_ext_self', None)):
            return False
        if cls in self._exception_classes:
            return False
        rt = getattr(self, 'current_return_type', None)
        if rt is None or getattr(rt, 'name', None) in (None, "void"):
            return False
        return self.map_type(rt, is_return=True).startswith("::std::shared_ptr")

    def _self_assign_shared_ok(self) -> bool:
        """True when `self` may be assigned to an object property via
        shared_from_this(): an instance method (not a constructor, where no
        shared owner exists yet) of a program class that isn't an exception."""
        cls = self.current_class
        if (not cls or cls not in self.classes or self.current_method_is_class_method
                or getattr(self, '_ext_self', None) or cls in self._exception_classes):
            return False
        scope = self.scope_stack[-1] if self.scope_stack else ""
        return not scope.endswith("::init")

    def _compute_esft_required(self) -> set:
        """Roots of the class hierarchies in which an instance method returns
        `self` (see _self_shared_ok), hands `self` to a closure under a name
        (`with:<self as app>`, lowered to a shared owner of the enclosing
        object: codegen_expressions._enclosing_self_owner) or passes `self` as a
        message argument (codegen_messages._gen_arg). All need
        `shared_from_this()`, which must come from the root of the hierarchy
        so every subclass's `this` can reach it."""
        def returns_self(node, seen):
            if id(node) in seen:
                return False
            seen.add(id(node))
            if isinstance(node, ReturnStatement) and isinstance(node.value, SelfExpr):
                return True
            if (isinstance(node, Assignment) and isinstance(node.value, SelfExpr)
                    and isinstance(node.target, DotAccess)):
                return True
            if isinstance(node, CaptureItem) and node.name == "self":
                return True
            if isinstance(node, MessagePart) and isinstance(node.argument, SelfExpr):
                return True      # `[k take:self]` — codegen_messages._gen_arg
            if isinstance(node, VarDecl) and isinstance(node.value, SelfExpr):
                return True      # `Mint me = self;` — codegen_statements.gen_var_decl
            if isinstance(node, Assignment) and isinstance(node.value, SelfExpr):
                return True      # `me = self;`
            if isinstance(node, list):
                return any(returns_self(x, seen) for x in node)
            if isinstance(node, (ASTNode, MessagePart, CaptureItem, MethodParam)):
                return any(returns_self(v, seen) for v in vars(node).values()
                           if isinstance(v, (list, ASTNode, MessagePart)))
            return False

        required = set()
        for name, decl in self.classes.items():
            if name in self._exception_classes:
                continue
            members = []
            for m in decl.members:
                members.extend(m.members if isinstance(m, VisibilityBlock) else [m])
            if not any(isinstance(m, MethodDecl) and not m.is_class_method
                       and returns_self(m.body, set()) for m in members):
                continue
            root = name
            while self.classes[root].superclass in self.classes:
                root = self.classes[root].superclass
            required.add(root)
        return required

    def _begin_member(self, tpl_line, prefix, ret, name, params, suffix, def_suffix, inline=True):
        return _begin_member(self, tpl_line, prefix, ret, name, params, suffix, def_suffix, inline=inline)

    def _end_member(self, member, deduced=False):
        return _end_member(self, member, deduced)

    def flush_deferred_definitions(self):
        return flush_deferred_definitions(self)

    def _method_is_overridden(self, class_name, decl, ret, params):
        return _method_is_overridden(self, class_name, decl, ret, params)

    def _self_send_impl_name(self, class_name, cpp_name):
        return _self_send_impl_name(self, class_name, cpp_name)

    def gen_class(self, decl: ClassDecl):
        """Generate C++ class definition from Yeet class declaration."""
        self._check_invocation_subclass(decl)
        return _gen_class_original(self, decl)

    # ── Invocation subclasses — the Coordinator's unit ──

    def _reaches_invocation(self, class_name) -> bool:
        """True when `class_name`'s superclass chain ends at Core's `Invocation` — the
        class is a Coordinator unit whose `run` executes on a worker-pool thread."""
        seen = set()
        cur = class_name
        while cur and cur not in seen:
            seen.add(cur)
            if cur == "Invocation":
                return cur not in self.classes      # the program may declare its own Invocation (L1)
            d = self.classes.get(cur)
            if d is None:
                return False
            cur = d.superclass
        return False

    def _check_invocation_subclass(self, decl):
        """The half of the unit's threading contract the compiler can see (§4.8), enforced on
        every class whose chain reaches `Invocation`:
          (i)  stored properties must be a VALUE (receiver_form == 'value', incl. collections,
               enums, structs), a SERIALIZED object, or a registry object (a manifest type: a
               Broker, a cell, …) — the capture classifier's rule applied to fields, because
               `run` reads them from a pool thread; a plain user object is the error;
          (ii) the reserved names: a property or method may not be called `run` (other than
               the override itself), `label`, `setLabel:`, `isCancelled` or `cancel` — a
               `String label;` field would hide the base's `label()`;
          (iii) the override is `- (String) run` — no parameters, a String result.
        (`run` itself is compiled as a cross-lane body in gen_method.)"""
        if not self._reaches_invocation(decl.name):
            return
        reserved = {"run", "label", "setLabel", "isCancelled", "cancel"}
        for m in decl.members:
            if isinstance(m, (PropertyDecl, ComputedPropertyDecl)):
                nm = getattr(m, 'name', None)
                if nm in reserved:
                    raise CodeGenError(
                        f"'{decl.name}' is an Invocation (a Coordinator unit): a property may not be named "
                        f"'{nm}' — it would hide Invocation's own `{nm}`. Rename it (e.g. '{nm}Text').",
                        getattr(m, 'line', None), getattr(m, 'col', None))
            if isinstance(m, PropertyDecl):
                ta = m.type_annotation
                t = getattr(ta, 'name', None) if ta is not None else None
                if t is None:
                    raise CodeGenError(
                        f"'{decl.name}' is an Invocation (a Coordinator unit): the type of property '{m.name}' "
                        f"must be known, because `run` reads it from a worker-pool thread.",
                        getattr(m, 'line', None), getattr(m, 'col', None))
                if self.receiver_form(t) == "value":
                    continue                      # a value: a copy shares nothing
                if self._is_serialized_type(t):
                    continue                      # a serialized object marshals its own mutations
                if t not in self.classes:
                    continue                      # a registry object (a Broker, a cell, a Socket …)
                raise CodeGenError(
                    f"'{decl.name}' is an Invocation (a Coordinator unit) whose `run` executes on a worker-pool "
                    f"thread, but its property '{m.name}' is a '{t}' — a class extending a native type with no lane "
                    f"kind, which another lane may not reach. Give the unit a value snapshot of what it needs (the "
                    f"fields are its inputs, written before register:), or a class of this program (homed; its "
                    f"calls are marshalled).",
                    getattr(m, 'line', None), getattr(m, 'col', None))
            if isinstance(m, MethodDecl) and not m.is_class_method:
                sel = ":".join(m.selector_parts) + (":" if m.params else "")
                if sel == "run":
                    rt = m.return_type
                    if m.params or rt is None or getattr(rt, 'name', None) != "String":
                        raise CodeGenError(
                            f"'{decl.name}' is an Invocation (a Coordinator unit): its `run` override must be "
                            f"`- (String) run` — no parameters, a String result (the unit's value in the result set).",
                            getattr(m, 'line', None), getattr(m, 'col', None))
                elif m.selector_parts and m.selector_parts[0] in reserved and (len(m.selector_parts) == 1):
                    raise CodeGenError(
                        f"'{decl.name}' is an Invocation (a Coordinator unit): a method may not be named "
                        f"'{sel}' — it is Invocation's own. Only `- (String) run` is overridable.",
                        getattr(m, 'line', None), getattr(m, 'col', None))

    def _gen_class_original(self, decl: ClassDecl):
        return _gen_class_original(self, decl)


    def _is_yeettest_subclass(self, decl: ClassDecl) -> bool:
        """Check if a class is a YeetTest subclass (directly or transitively)."""
        return _is_yeettest_subclass(self, decl)


    def _class_uses_metaclass(self, decl: ClassDecl) -> bool:
        """Whether a class participates in the metaclass model."""
        return _class_uses_metaclass(self, decl)


    def _iter_class_methods(self, decl: ClassDecl):
        """Yield all user-defined + methods of a class."""
        return _iter_class_methods(self, decl)


    def _ancestor_has_class_method(self, class_name: str, cpp_name: str) -> bool:
        """Whether a strict ancestor defines a + method with this C++ name."""
        return _ancestor_has_class_method(self, class_name, cpp_name)


    def _resolve_class_method(self, class_name: str, cpp_name: str) -> bool:
        """Whether class_name or an ancestor defines a + method with this C++ name."""
        return _resolve_class_method(self, class_name, cpp_name)


    def _is_ytobject_subclass(self, decl: ClassDecl) -> bool:
        """Check if a class is a YTObject subclass (directly or transitively)."""
        return _is_ytobject_subclass(self, decl)


    def _has_describe_method(self, decl: ClassDecl) -> bool:
        """Check if a class explicitly defines a describe method."""
        return _has_describe_method(self, decl)

    def _overrides_native_string_method(self, class_name, decl) -> bool:
        """Does this method override a native base's String-returning virtual (Onevalue phase 3)?"""
        return _overrides_native_string_method(self, class_name, decl)


    def _gen_default_describe(self, decl: ClassDecl, public_members: list):
        """Generate a default describe() method for YTObject subclasses.
        Reflects class name and all non-private properties."""
        return _gen_default_describe(self, decl, public_members)


    def gen_class_member(self, member: ASTNode, class_name: str):
        return gen_class_member(self, member, class_name)


    def _find_super_init_call(self, body):
        """
        Scan the top level of an init body for an explicit [super initXxx:arg ...]
        statement.  Returns (index, MessageSend) if found, else (None, None).

        We only look at the first ExprStatement that is a MessageSend whose receiver
        is SuperExpr and whose first selector part starts with "init".  A super method
        call anywhere else in the body is left alone (it will be emitted normally).
        """
        return _find_super_init_call(self, body)


    def gen_init(self, decl: InitDecl, class_name: str):
        """Generate constructor (init) method for a class."""
        return _gen_init_original(self, decl, class_name)

    def _gen_init_original(self, decl: InitDecl, class_name: str):
        return _gen_init_original(self, decl, class_name)


    def gen_method(self, decl: MethodDecl, class_name: str):
        """Generate instance or class method for a class."""
        # An Invocation subclass's `run` executes on a worker-pool thread (a Coordinator
        # unit, §4.8): compile its body as a cross-lane body, exactly as a subscribeAsync:
        # handler's — a call to a home-laned object inside it is a synchronous hop (D16/D18).
        # It runs on the pool (a Coordinator unit goes through offload), so blocking in it is free
        # for H6's purposes (_offload_body).
        if (not decl.is_class_method and decl.selector_parts == ["run"] and not decl.params
                and self._reaches_invocation(class_name)):
            _old_ctx = getattr(self, '_thread_context', 'ui')
            self._thread_context = 'background'
            _old_off = getattr(self, '_offload_body', False)
            self._offload_body = True
            self._cross_lane_body_lines.append(getattr(decl, 'line', None))   # (H6) a cross-lane body
            try:
                return _gen_method_original(self, decl, class_name)
            finally:
                self._thread_context = _old_ctx
                self._offload_body = _old_off
        return _gen_method_original(self, decl, class_name)

    def _gen_method_original(self, decl: MethodDecl, class_name: str):
        return _gen_method_original(self, decl, class_name)


    def gen_computed_property(self, decl: ComputedPropertyDecl):
        """Generate computed property getter/setter methods."""
        return _gen_computed_property_original(self, decl)

    def _gen_computed_property_original(self, decl: ComputedPropertyDecl):
        return _gen_computed_property_original(self, decl)


    def get_class_protocols(self, class_name: str) -> List[str]:
        return get_class_protocols(self, class_name)


    # Container types: the two built-in list types and anything that inherits
    # from them (directly or transitively) or declares <UIContainer>.
    _BUILTIN_CONTAINER_TYPES = frozenset({"HorizontalList", "VerticalList", "GridContainer", "UIContainer", "Expander"})

    def _is_container_type(self, type_name: str) -> bool:
        """
        Return True if type_name is, or inherits from, a UI container type.

        Walks the full Yeet superclass chain so that user-defined subclasses
        of HorizontalList / VerticalList (or classes that declare <UIContainer>)
        are also recognised as containers.
        """
        return _is_container_type(self, type_name)


    # ------------------------------------------------------------------
    # Helpers
    # ------------------------------------------------------------------

    def gen_param_list(self, params: List[MethodParam]) -> str:
        return gen_param_list(self, params)

    def template_params(self, params: str):
        return template_params(self, params)


    def method_cpp_name(self, selector_parts: List[str]) -> str:
        return method_cpp_name(self, selector_parts)


    # ------------------------------------------------------------------
    # Extension methods / retroactive trait conformance (`extend` blocks)
    # ------------------------------------------------------------------

    _NATIVE_EXT_TARGETS = frozenset({
        "String", "Int", "Float", "Bool", "Array", "Map", "Set",
    })

    def _ext_key(self, ns: str, target: str, selector_parts: List[str]):
        """An extension's key: its module's namespace, the type its `extend`
        block names, the selector. Two modules may add one selector to one
        type (imports D10, step 3-7b)."""
        return (ns, target, "_".join(selector_parts))

    @staticmethod
    def _ext_namespace(ext):
        """The C++ namespace of the module an `extend` block belongs to."""
        return getattr(ext, '_cpp_ns', None) or _qualify.APP

    def _ext_fn_name(self, target: str, selector_parts: List[str]) -> str:
        """An extension's function, declared in its module's namespace and
        named by the Yeet name of the type it extends (the C++ overloads keep
        two same-named types of other modules apart; imports D13, step 3-7b)."""
        return f"__ext_{_qualify.yeet_name(target)}_{self.method_cpp_name(selector_parts)}"

    def _ext_fn_ref(self, ns: str, target: str, selector_parts: List[str]) -> str:
        """An extension's function, named in full: `::app::__ext_String_shout`."""
        return f"::{ns}::{self._ext_fn_name(target, selector_parts)}"

    def _ext_receiver_cpp(self, target: str) -> str:
        """C++ type of the extension receiver (`self`): scalar value types by
        const-ref, String as the Value itself, user classes by shared_ptr.

        String is a Value, not `const ::std::string&` (platform handoff
        "self corrupted as rvalue"): a String slot is a Value
        everywhere else (Onevalue D1), so a `const ::std::string&` receiver
        was bound through Value::operator const std::string&, which for an
        inline (<= 14 byte) string is a reference into the lane's str()
        scratch ring. The ring rotates every kStrScratch small-string str()
        reads, so once the body made 8+ of them through any callee — a
        per-character loop over `self` is enough — `self` silently read as
        whichever one-character string last used that slot. Int/Float/Bool
        receivers are unaffected: their conversion yields a temporary that
        lives for the whole call."""
        if target == "String":
            return VALUE_CPP
        prim = {"Int": "int64_t", "Float": "double", "Bool": "bool"}
        if target in prim:
            return f"const {prim[target]}&"
        if target in self.classes:
            return f"::std::shared_ptr<{self._cpp_name(target)}>"
        # Native container / other stdlib value type.
        return f"const {self._stdlib_type_to_cpp(target)}&"

    def _ext_error(self, node, message: str):
        raise CodeGenError(message, getattr(node, 'line', None), getattr(node, 'col', None))

    def _ext_shadows_builtin(self, target: str, selector_key: str) -> bool:
        """Whether `[target selector]` already names a built-in, so an `extend`
        block adding it should be refused with the friendly shadow diagnostic.
        Two authoritative sources, no hand-maintained copy:
        the module routing tables (every selector a manifest drives), and the
        String property ladder's canonical table in codegen_core (the String
        built-ins still lowered by hardcoded codegen). Dispatch precedence does
        not depend on this — the extension lookup is a fallthrough below the
        built-in dispatch — so a miss here is only a lost diagnostic, never a
        wrong lowering."""
        reg = getattr(self, "_bandolier", None)
        if reg is not None and reg.has_routing(target):
            if reg.routing_entry(target, selector_key) is not None:
                return True
        return target == "String" and selector_key in STRING_BUILTIN_PROPERTIES

    def _class_has_method(self, class_name: str, selector_parts: List[str]) -> bool:
        sel = "_".join(selector_parts)
        t = class_name
        seen = set()
        while t and t in self.classes and t not in seen:
            seen.add(t)
            for mem in self.classes[t].members:
                if mem.__class__.__name__ == "MethodDecl" and "_".join(mem.selector_parts) == sel:
                    return True
            t = self.classes[t].superclass
        return False

    def _register_extensions(self, program):
        """First pass for `extend` blocks: build the dispatch registry and run
        validation (unknown target, a selector a module adds twice to one type,
        built-in/member shadow, and protocol conformance completeness). Two
        modules may add the same selector to one type; one module adding it
        twice is an error at the second declaration (imports D10, step 3-7b).
        An error names the `extend` block's own file."""
        before = getattr(self, 'current_source_file', None)
        for ext in [d for d in program.declarations if isinstance(d, ExtendDecl)]:
            target = ext.target
            ns = self._ext_namespace(ext)
            self.current_source_file = getattr(ext, '_source_file', None) or getattr(self, 'yeet_source_file', None)
            if target not in self._NATIVE_EXT_TARGETS and target not in self.classes:
                self._ext_error(ext, f"cannot extend unknown type '{target}' "
                                     f"(not a native type or a declared class)")
            for m in ext.members:
                key = self._ext_key(ns, target, m.selector_parts)
                sel = key[2]
                if key in self._extensions:
                    self._ext_error(m if getattr(m, 'line', None) else ext,
                                    f"extension method '{sel}' on '{target}' "
                                    f"is defined more than once in this module")
                if self._ext_shadows_builtin(target, sel):
                    self._ext_error(ext, f"extension method '{sel}' on '{target}' "
                                         f"shadows a built-in method")
                if target in self.classes and self._class_has_method(target, m.selector_parts):
                    self._ext_error(ext, f"extension method '{sel}' on '{target}' "
                                         f"shadows an existing method")
                self._extensions[key] = m
                self._extension_targets.setdefault((ns, target), []).append(m)
                self._ext_by_method[id(m)] = ext
            for proto in ext.protocols:
                self._ext_protocols.setdefault(target, set()).add(proto)
                if proto not in self.protocols:
                    self._ext_error(ext, f"unknown protocol '{proto}' in extend block for '{target}'")
                for pm in self.protocols[proto].methods:
                    if self._ext_key(ns, target, pm.selector_parts) not in self._extensions:
                        self._ext_error(ext, f"'{target}' does not satisfy '{proto}': "
                                             f"missing '{'_'.join(pm.selector_parts)}'")
        self.current_source_file = before

    def _extension_lookup(self, recv_type: Optional[str], selector_key: str, node=None):
        """The extension function a send reaches, named in full, or None.

        The receiver pass attributes each send (step 2-2) and, among the
        extensions two modules may add with one selector to one type, picks by
        D10's rule (the file's own module's, else the one it imports); it marks
        the send's node with the extension it reaches, and the call goes there
        (imports step 3-7b). A send it didn't type (or a program codegen got
        on its own) finds the extension on the receiver's type, walking the
        superclass chain, by the same rule: the module of the declaration being
        emitted, else its file's `Type+` entries, else the first namespace."""
        m = getattr(node, '_yeet_extension', None) if node is not None else None
        if m is not None and id(m) in self._ext_by_method:
            ext = self._ext_by_method[id(m)]
            return self._ext_fn_ref(self._ext_namespace(ext), ext.target, m.selector_parts)
        if not recv_type:
            return None
        t = recv_type
        seen = set()
        while t and t not in seen:
            seen.add(t)
            cands = sorted((ns, m) for (ns, tt, s), m in self._extensions.items()
                           if tt == t and s == selector_key)
            if cands:
                own = self._calling_namespace()
                imported = self._calling_imports()
                name = _qualify.yeet_name(t)
                ns, m = next(((n, x) for n, x in cands if n == own), None) \
                    or next(((n, x) for n, x in cands if (n, name) in imported), None) or cands[0]
                return self._ext_fn_ref(ns, t, m.selector_parts)
            t = self.classes[t].superclass if t in self.classes else None
        return None

    def _calling_namespace(self):
        """The namespace of the module whose code is being emitted."""
        d = self._current_decl
        if d is None:
            return None
        return self._ext_namespace(d) if isinstance(d, ExtendDecl) else self._decl_namespace(d)

    def _calling_imports(self):
        """The `Type+[Category]` entries of the file whose code is being
        emitted, as (namespace, Type): the bindings record them on each
        declaration as (wad, Type, category|None). Codegen only picks which
        module wins for an untyped send, which never needs the category (a
        selector is unique per module+Type across categories, rule 5), so the
        category is dropped here; the receiver pass already enforced per-category
        visibility."""
        d = self._current_decl
        return {(_qualify.namespace("wad", w), t) for w, t, _cat in getattr(d, '_ext_imports', None) or ()}

    def _gen_extensions(self):
        """Emit extension method definitions, each in its module's namespace
        (imports step 3-7b). Prototypes are emitted separately and earlier (see
        _gen_extension_prototypes) so class method bodies and main can call
        extensions regardless of emission order."""
        if not self._extension_targets:
            return
        before, marked = getattr(self, 'current_source_file', None), None
        for (ns, target), methods in self._extension_targets.items():
            self._enter_namespace(ns)
            for m in methods:
                ext = self._ext_by_method[id(m)]
                # Its frames and compile errors name its own file.
                self.current_source_file = getattr(ext, '_source_file', None) or getattr(self, 'yeet_source_file', None)
                if self.current_source_file != marked:
                    self._emit_file_marker()
                    marked = self.current_source_file
                self._gen_extension_method(ext, m)
                self.blank()
        self._leave_namespace()
        # What follows (main) keeps the file it had before the extensions.
        self.current_source_file = before
        if marked != before:
            self._emit_file_marker()

    def _gen_extension_prototypes(self):
        """Forward-declare every extension function, up front and in its
        module's namespace, so any call site (class bodies, main, other
        extensions) resolves regardless of order."""
        if not self._extension_targets:
            return
        for (ns, target), methods in self._extension_targets.items():
            self._enter_namespace(ns)
            for m in methods:
                ret = self.map_type(m.return_type, is_return=True) if m.return_type else "void"
                params, tpl = self.template_params(self.gen_param_list(m.params))
                recv = f"{self._ext_receiver_cpp(target)} __self"
                sig = recv + (f", {params}" if params else "")
                if tpl:
                    self.emit(f"template<{', '.join(tpl)}>")
                self.emit(f"{ret} {self._ext_fn_name(target, m.selector_parts)}({sig});")
        self._leave_namespace()
        self.blank()

    def _gen_extension_method(self, ext, m):
        target = ext.target
        # --value-report labels (zip 17): set before the signature is mapped so the
        # parameter and return sites are recorded under this extension's name.
        _vr_prev = getattr(self, '_vr_method', None)
        self._vr_method = f"extend {_qualify.yeet_name(target)} -{':'.join(m.selector_parts) + (':' if m.params else '')}"
        for _p in (m.params or ()):
            if getattr(_p, 'type_annotation', None) is not None:
                setattr(_p.type_annotation, '_vr_label', f"param {_p.name}")
        if m.return_type is not None:
            setattr(m.return_type, '_vr_label', "return")
        ret = self.map_type(m.return_type, is_return=True) if m.return_type else "void"
        params, tpl = self.template_params(self.gen_param_list(m.params))
        if tpl:
            self.emit(f"template<{', '.join(tpl)}>")
        recv = f"{self._ext_receiver_cpp(target)} __self"
        sig = recv + (f", {params}" if params else "")
        fn = self._ext_fn_name(target, m.selector_parts)
        self.emit(f"{ret} {fn}({sig}) {{")
        self.indent()

        label = f"extend {_qualify.yeet_name(target)}::{':'.join(m.selector_parts)}"
        self.scope_stack.append(label)
        self.declared_vars[self.scope_stack[-1]] = set()
        self._current_method_body = m.body               #
        self._sub_locals = {}

        old = (self._ext_self, self._ext_self_type, self.current_class,
               self.current_method_is_class_method, self.current_return_type,
               self._current_decl)
        self._ext_self = "__self"
        self._ext_self_type = target
        self._current_decl = ext
        # current_class is set for class targets so `self.publicProp` resolves to
        # a member; left None for native targets so `self.foo` routes by type.
        self.current_class = target if target in self.classes else None
        self.current_method_is_class_method = False
        self.current_return_type = m.return_type

        src_file = getattr(self, 'current_source_file', None) or getattr(self, 'yeet_source_file', '') or ''
        entry_line = m.line if getattr(m, 'line', None) else 0
        if self._traces_on():
            self.emit(f'::Yeet::Core::_YeetFrameGuard _yeet_frame("{label}", "{self._display_source_path(src_file)}", {entry_line});')

        # Scope local var types to this method: snapshot before the body and
        # restore after, so locals (and params) declared here don't leak into
        # later declarations in a merged build. declared_vars is already scoped
        # this way; _var_types previously scoped only parameters, so a local's
        # type could bleed across files and mis-resolve an identically-named
        # binding elsewhere.
        _saved_var_types = dict(self._var_types)
        _saved_var_nullable = dict(self._var_nullable)  # null_safety B-1: in lockstep
        _saved_narrowed = self._narrowed_nonnull         # null_safety B-2: reset per method
        self._narrowed_nonnull = set()
        # The extension method's parameters are in scope for its body, including
        # for a closure's with:<...> capture check (codegen_expressions); regular
        # methods set this too (codegen_classes). Saved and restored like a class
        # method's, so a merged build doesn't leak them across files.
        _saved_params = getattr(self, '_method_param_names', set())
        self._method_param_names = {p.name for p in m.params if p.name}
        _saved_member_names = getattr(self, '_member_names', None)
        self._member_names = self._names_declared_in(m)
        for param in m.params:
            if param.name and param.type_annotation:
                self._var_types[param.name] = param.type_annotation.name
                self._bind_param_nullability(param.name, param.type_annotation)
        # Tranche 1 for extension bodies too (zip 17): raw scalar locals and parameters,
        # the Float-parameter widening, and the report label — the same seams as
        # _gen_method_original. The receiver `__self` is not a slot (a scalar one is
        # already `const T&`).
        _prev_raw = self._begin_scalar_method(m, params_ok=True)
        _raw_block = self.emit_scalar_param_prologue()
        for stmt in m.body:
            self.gen_statement(stmt)
        if _raw_block:
            self.dedent()
            self.emit("}")
        if getattr(self, 'value_report', False):
            self._annotate_value_sites(m)
        self._raw_locals = _prev_raw
        self._vr_method = _vr_prev
        self._var_types.clear()
        self._var_types.update(_saved_var_types)
        self._var_nullable.clear()
        self._var_nullable.update(_saved_var_nullable)
        self._narrowed_nonnull = _saved_narrowed
        self._method_param_names = _saved_params
        self._member_names = _saved_member_names

        (self._ext_self, self._ext_self_type, self.current_class,
         self.current_method_is_class_method, self.current_return_type,
         self._current_decl) = old
        self._finish_subscription_check()                #
        self.scope_stack.pop()
        self.dedent()
        self.emit("}")


    # ------------------------------------------------------------------
    # Statements
    # ------------------------------------------------------------------

    def gen_statement(self, stmt: Statement):
        """Translate a Yeet statement to C++."""
        return self._gen_statement_original(stmt)

    def _gen_statement_original(self, stmt: Statement):
        """Original statement generation implementation."""
        return _gen_statement_original(self, stmt)


    def gen_var_decl(self, stmt: VarDecl):
        return gen_var_decl(self, stmt)


    def gen_assignment(self, stmt: Assignment):
        # a property WRITE on a home-laned
        # object from a cross-lane body is a synchronous call on its lane, like a read: the whole
        # assignment statement is rendered with the receiver spelled `__yeet_r` and run through
        # rt::yeet_run_on — `obj.count = v` becomes
        #     yeet_run_on(obj, ".count=", "Stats", [=](const auto& __yeet_r) { __yeet_r->count = v; });
        # The right-hand side is evaluated inside the body (on the receiver's lane): correct under
        # D18 — any home-laned object it reads is itself reached by a nested hop — and atomic with
        # the write, which matters for `obj.count += 1`.
        _tc = getattr(self, '_thread_context', 'ui')
        if _tc in ('background', 'loop') and isinstance(stmt.target, DotAccess) \
                and not isinstance(stmt.target.receiver, SelfExpr):
            _rt = self._infer_type(stmt.target.receiver)
            if self._is_serialized_type(_rt) or self._is_data_native(_rt):
                _prop = stmt.target.property_name
                self._note_hop_site(_rt, "." + _prop + "=", getattr(stmt, 'line', None), _tc, "call site")
                _recv_cpp = self.gen_expr(stmt.target.receiver)
                _buf = self.outputs[self._active_stream]
                _mark = len(_buf)
                _old_indent = self.indent_level
                self.indent_level = 0
                self._dot_recv_override = "__yeet_r"
                try:
                    gen_assignment(self, stmt)
                finally:
                    self._dot_recv_override = None
                    self.indent_level = _old_indent
                _body = " ".join(l.strip() for l in _buf[_mark:])
                del _buf[_mark:]
                self.emit(f'::Yeet::Core::rt::yeet_run_on({_recv_cpp}, ".{_prop}=", "{_rt}", '
                          f'[=](const auto& __yeet_r) {{ {_body} }});')
                return
        return gen_assignment(self, stmt)


    def _collect_chain(self, expr, op: str) -> list:
        """Flatten a left-associative binary chain into a list of leaf expressions.

        Given  (((a || b) || c) || d)  and op='||',
        returns [a, b, c, d] as AST nodes.
        Only descends into the left arm; right arms that are themselves chains
        with the same op are also flattened.
        """
        return _collect_chain(self, expr, op)


    def _wrap_condition(self, cond_expr, keyword: str = "if") -> list:
        """Format a boolean condition for a C++ if/while/else-if header.

        Accepts either a pre-generated string or an AST expression node.

        If the full condition fits on one line (<=100 chars total), returns a
        single-element list.  Otherwise tries to split at top-level || or &&
        so each clause is on its own continuation line:

            if (a == b
                || c == d
                || e == f) {

        When given an AST node for a chain of || or && at the same level,
        flattens the tree first so each leaf becomes one clause regardless of
        how deeply nested the generated parens are.
        """
        return _wrap_condition(self, cond_expr, keyword)


    def gen_if(self, stmt: IfStatement):
        return gen_if(self, stmt)


    def gen_guard(self, stmt: GuardStatement):
        return gen_guard(self, stmt)


    def gen_match(self, stmt: MatchStatement):
        return gen_match(self, stmt)


    def gen_try_catch(self, stmt: TryCatchStatement):
        return gen_try_catch(self, stmt)


    def gen_repeat(self, stmt: RepeatStatement):
        return gen_repeat(self, stmt)


    def gen_until(self, stmt: UntilStatement):
        return gen_until(self, stmt)


    # ------------------------------------------------------------------
    # Type inference (best-effort for codegen routing)
    # ------------------------------------------------------------------

    def _infer_type(self, expr: Expression) -> Optional[str]:
        """Best-effort inference of the Yeet type of an expression."""
        t = _infer_type(self, expr)
        if t is None and isinstance(expr, MessageSend) and getattr(self, '_extensions', None):
            # A send that reaches an extension method has the extension's
            # declared return type, so `const loud = ["hi" shout];` is a String
            # and Yeet's members (`loud.isEmpty`) resolve on it (issue 2.30).
            m = self._extension_method_decl(expr)
            rt = getattr(m, 'return_type', None) if m is not None else None
            if rt is not None and rt.name and rt.name != "void":
                return rt.name
        return t

    def _expr_is_nullable(self, expr) -> bool:
        """Local, best-effort: may this expression yield null HERE, at this use
        site? (null_safety design B-1.)

        The B-1 sources of nullability are the guard-send / optional-dot results
        (`[?recv sel]`, `recv.?member` — flagged `optional` on the node, since
        they short-circuit to null) and any local or parameter that is either
        declared `T?` or was initialised from such a result (tracked in
        _var_nullable). `a ?? b` coalesces the optional away, so it is never
        null. No whole-program flow analysis (design §6 scope guard); work item
        A extends the nullable sources to manifest `T?` returns.
        """
        if expr is None:
            return False
        # The literal `null` IS null. Without this, `[g hello:null]` into a `(String)`
        # parameter, `return null;` from a `(T)` method, and `T? x = null;` (which then
        # NARROWED x to non-null, since its initialiser was "not nullable") all passed
        # the checks — the first two reached C++ as a nullptr-built std::string / a
        # null return, the third was a soundness hole in narrowing.
        if isinstance(expr, NullLiteral):
            return True
        # The dot form of a user class's no-argument method is that send (handoff #2).
        if isinstance(expr, DotAccess) and self._dot_form_user_method(expr) is not None:
            return self._expr_is_nullable(self._dot_form_as_send(expr))
        # `[?recv sel]` / `recv.?member` short-circuit to null -> result optional.
        # Otherwise a send / access is nullable when its RESULT type is nullable
        # (native `T?` return via A, or a user method / property declared `T?`).
        if isinstance(expr, (MessageSend, DotAccess)):
            if getattr(expr, 'optional', False):
                return True
            # Native `T?` return nullability drives enforcement only under the
            # opt-in strict-null mode; its repo-wide rollout (the ~200-site
            # migration of the loud-fail DataTree idiom) is a deferred team
            # decision (see docs/yeet_null_safety_handoff_rev2.md §7).
            if getattr(self, '_strict_null', False):
                return self._result_nullable(expr)
            return False
        # `a ?? b` — the coalesce removes the optional.
        if isinstance(expr, OrExpr):
            return False
        # A tracked local/param: nullable per its declaration or initialiser,
        # UNLESS a flow guard has proven it non-null at this point (narrowing).
        if isinstance(expr, IdentifierExpr):
            if expr.name in self._narrowed_nonnull:
                return False
            return bool(self._var_nullable.get(expr.name, False))
        # A ternary may be null when either arm may be (found with the
        # handoff's null work: `String s = c ? null : "a";` passed the check and
        # crashed at run time — "basic_string: construction from null" — because a
        # ternary was never a nullable source). Each arm is judged under what the
        # condition proves for it, as gen_expr emits it: `a != null ? a : 0` is not
        # nullable.
        if type(expr).__name__ == "TernaryExpr":
            _save = set(self._narrowed_nonnull)
            try:
                self._narrowed_nonnull = _save | self._nonnull_when_true(expr.condition)
                if self._expr_is_nullable(expr.true_val):
                    return True
                self._narrowed_nonnull = _save | self._nonnull_when_false(expr.condition)
                return self._expr_is_nullable(expr.false_val)
            finally:
                self._narrowed_nonnull = _save
        return False

    def _coalesce_left_nullable(self, expr) -> bool:
        """May the LEFT of `a ?? b` be null in C++ — a nullable binding not narrowed
        here, a guard-send / guard-dot, or a send / property whose declared result is
        `T?` (the facts _result_nullable knows, whatever the strict-null mode)? Decides
        whether `??` names its result type (yeet_or_as<R>, Onevalue phase 2)."""
        if isinstance(expr, NullLiteral):
            return True
        if isinstance(expr, (MessageSend, DotAccess)):
            return bool(getattr(expr, 'optional', False)) or self._result_nullable(expr)
        if isinstance(expr, IdentifierExpr):
            if expr.name in self._narrowed_nonnull:
                return False
            return bool(self._var_nullable.get(expr.name, False))
        return False

    def _lookup_method_decl(self, type_name, sel):
        """The MethodDecl for selector `sel` on `type_name` (walking the
        superclass chain), or None. Mirrors the user-class lookup in _infer_type."""
        if type_name in self.enums and type_name not in self.classes:
            for m in (self.enums[type_name].methods or ()):
                if ('_'.join(m.selector_parts) if m.selector_parts else '') == sel:
                    return m
            return None
        cls = type_name
        seen = set()
        while cls and cls in self.classes and cls not in seen:
            seen.add(cls)
            decl = self.classes[cls]
            def _iter(members):
                for m in members:
                    if isinstance(m, MethodDecl):
                        yield m
                    elif isinstance(m, VisibilityBlock):
                        yield from _iter(m.members)
            for m in _iter(decl.members):
                msel = '_'.join(m.selector_parts) if m.selector_parts else ''
                if msel == sel:
                    return m
            cls = decl.superclass
        return None

    def _is_homed_class(self, name) -> bool:
        """ True for a USER class that carries the home-lane machinery —
        the home word (declared by the root of its user hierarchy, inherited below it) and the one
        trampoline shape on every public instance method: every user class whose superclass chain
        is user classes only (or none). Excluded, each for a reason: exception classes (thrown
        across lanes as values, read where caught); classes extending a NATIVE type (a TimerHandler,
        an Invocation unit the pool runs, a PacketHandler, a widget): the native base owns the
        threading contract and calls the methods through its own virtual interface — a trampoline
        there would route a Coordinator unit's `run` back to the lane that made it."""
        d = self.classes.get(name) if name else None
        if d is None or name in self._exception_classes:
            return False
        if self._is_lane_free_class(name):
            return False                              # immutable: nothing for a lane to guard
        cur = d
        while True:
            # a "protocol" that is not one of the program's own is a native (ethereal) base —
            # `class Banner <Overlay>`, `class B <UIClickable>` — with its own esft and contract
            if any(pr not in self.protocols for pr in (cur.protocols or [])):
                return False
            if not cur.superclass:
                return True
            if cur.superclass not in self.classes:
                return False                          # a native base: its contract, not ours
            cur = self.classes[cur.superclass]

    def _is_lane_free_class(self, name) -> bool:
        """ True for an IMMUTABLE value class: its whole user hierarchy (root and
        every descendant) holds only readonly/const state of immutable types, and holds some.
        A home lane exists to keep two lanes off state that changes; such an object's state is
        written once, in init, before any other lane can see it — so, like an exception, it
        crosses lanes as a value: no home word, no trampolines, no hop on a read. This is what
        makes a shared class constant (`Palette.RED`) free to read from any lane. Judged on the
        hierarchy's ROOT so a hierarchy is homed or lane-free as a whole; a class with no stored
        state at all is left homed (its methods keep their one-at-a-time lane ordering)."""
        cache = self.__dict__.setdefault('_lane_free_cache', {})
        if name in cache:
            return cache[name]
        if name not in self.classes:
            return False
        root = self._homed_root(name)
        free = _immutability_obstacle(self, root) is None
        if free:
            # some stored per-instance state somewhere in the hierarchy
            family = [c for c in self.classes if self._homed_root(c) == root]
            free = any(not getattr(m, 'is_class_const', False)
                       for c in family for m in _iter_property_decls(self.classes[c]))
        cache[name] = free
        return free

    def _homed_root(self, name):
        """The root of `name`'s user hierarchy — the class that declares `_yeet_home_lane`."""
        cur = self.classes.get(name)
        while cur is not None and cur.superclass in self.classes:
            cur = self.classes[cur.superclass]
        return cur.name if cur is not None else name

    def _reaches_registry_serialized(self, name) -> bool:
        """A user class whose superclass chain reaches a registry type marked serialized (a UI
        widget subclass): homed on main by the base's own marshalling (`_ui_post`)."""
        reg = getattr(self, '_bandolier', None)
        cur = self.classes.get(name)
        seen = set()
        while cur is not None and cur.superclass and cur.superclass not in seen:
            seen.add(cur.superclass)
            if cur.superclass not in self.classes:
                return reg is not None and reg.is_serialized(cur.superclass)
            cur = self.classes[cur.superclass]
        return False

    def _is_serialized_type(self, name) -> bool:
        """True if `name` is a home-laned type: a user class with the home-lane machinery
        (D17: every user class not excluded by _is_homed_class), a user subclass of a registry
        serialized type (a widget), or a registry type its manifest marks `serialized`. Calls to a
        home-laned object from another lane are marshalled to its lane (synchronous, D18)."""
        if not name:
            return False
        if self._is_homed_class(name) or self._reaches_registry_serialized(name):
            return True
        # Registry types carry the flag in their manifest `types` entry (S9).
        # Marked today: the 28 Yeet.Graphics.UI widget types (incl. `Window`) — so
        # this path is live, not future-proofing. (Core's `MutableString` was on the
        # list; it is a `data` native now.)
        # Guarded so a missing bandolier/API is simply "not serialized".
        reg = getattr(self, '_bandolier', None)
        if reg is not None and reg.is_serialized(name):
            return True
        return False

    def _lane_capture_element_type(self, name, t):
        """Element/value Yeet type of a captured collection local, or None.
        Handles both the `Array#T`/`Map#V`/`Set#T` spelling and the separate
        element-type tables keyed by variable name."""
        if t and '#' in t:
            return t.split('#')[-1]
        if t in ("Array", "Set"):
            # a literal's inferred element type (codegen_statements) is a
            # fallback for the lane check only — see _lane_literal_elem_types there.
            return (self._array_elem_types.get(name)
                    or getattr(self, "_lane_literal_elem_types", {}).get(name))
        if t == "Map":
            return self._map_value_types.get(name)
        return None

    def _check_cross_lane_captures(self, closure, enclosing_type):
        """ The capture check: what may cross into a cross-lane
        (background) closure, per captured name, by kind — and the roots of the crossing set (C1).

          captured                            → what happens
          a value (Int … String, enums,         copied, as today
            collections of values)
          a user class                          a reference; the object stays home; sends from the
                                                body go home. Until  flips the machinery to
                                                the inferred set, it must be a `serialized` class
                                                (the error names `--explain-lanes`). A root (C1).
          `self as x`                           a reference to self; the enclosing class crosses
                                                (C1) — and must be `serialized` for the same reason
          native `record`                       a reference; any read, anywhere (immutable)
          native `service`                      a reference; any send, anywhere (the C++ locks)
          native `data`                         a reference; every send, read or write from the body
                                                is a synchronous call on its home lane (rt::yeet_run_on,
                                                 queued, waited for, the value or the
                                                exception back on the caller)
          native `handle`                       moved: adopted by the body's lane on entry (H9,
                                                bundle-1 form); its origin binding is off-home
          native, unmarked                      compile error naming the type and the mark its
                                                module must carry
          `Array#T` / `Map#V` / `Set#T`         per T: copied / each element a reference / elements
                                                move; an untyped collection → error
          type unknown                          error (can't be shown safe)

        Enforced as a hard error by default; YEET_STRICT_LANES=0 (false/no/off) is the escape
        hatch that restores the permissive pre-migration behaviour while a straggler is migrated."""
        import os as _os
        _v = _os.environ.get("YEET_STRICT_LANES", "")
        strict = _v.lower() not in ("0", "false", "no", "off")
        reg = getattr(self, '_bandolier', None)
        where = f"line {getattr(closure, 'line', '?')}"

        def _reject(msg):
            if strict:
                raise CodeGenError(msg, line=getattr(closure, 'line', None))

        def _native_kind(t):
            """The lane kind of a native type, 'value' for a value/ref form, or None when the type
            is a ptr/handle-form native with no `/// @lane` mark (the A5 hole)."""
            if reg is None or t is None:
                return None
            base = t.rstrip('?')
            if self.receiver_form(base) == "value":
                return "value"
            k = reg.lane_kind(base)
            if k:
                return k
            if self._is_serialized_type(base):
                return "data"                 # the `serialized` list (the UI widgets): §6.3's `data`, until
            tt = reg.types.get(base) or {}
            if tt.get("form") in ("value", "ref"):
                return "value"
            return None

        def _is_native(t):
            if reg is None or t is None:
                return False
            base = t.rstrip('?')
            return base not in self.classes and (base in reg.types or reg.has_routing(base))

        def _native_root(t):
            """The first NATIVE type on a user class's superclass chain, or None (D17: a user class
            extending a native is governed by that native's lane kind)."""
            cur = self.classes.get(t)
            seen = set()
            while cur is not None and cur.superclass and cur.superclass not in seen:
                seen.add(cur.superclass)
                if cur.superclass not in self.classes:
                    return cur.superclass
                cur = self.classes[cur.superclass]
            return None

        def _check_object(nm, t, what):
            """One captured object (or collection element) of type t: user class or native."""
            base = t.rstrip('?')
            if base in self.classes:
                self._crossing.add_root(base, f"{what} captured into a cross-lane closure at {where}")
                if self._is_serialized_type(base):
                    return                    # (D17) homed: every user class whose bases are user classes
                nroot = _native_root(base)
                nk = _native_kind(nroot) if nroot else None
                if nk in ("value", "record", "service", "data", "handle"):
                    return                    # extends a native with a kind: §3.3's table applies to it (an Invocation unit is a handle: it moves)
                _reject(
                    f"'{nm}' (a '{base}') is captured into a cross-lane (background) closure, but '{base}' "
                    f"extends {nroot or 'a native type'}, which carries no lane kind — an object reached from another "
                    f"lane is either a class of this program (homed on the lane that made it; every call to it is "
                    f"marshalled) or a native whose module says how it crosses (`/// @lane handle|service|data|record`). "
                    f"Capture only the values the body needs, or have the object publish its results. "
                    f"(`yeet build --explain-lanes` lists every class that crosses a lane and why.)")
                return
            if _is_native(base):
                k = _native_kind(base)
                if k in ("value", "record", "service", "data", "handle"):
                    return                    # §3.3's table: admitted, each by its kind
                _reject(
                    f"'{nm}' (a '{base}') is captured into a cross-lane (background) closure, but '{base}' "
                    f"carries no lane kind — its module header must say how an instance behaves when it "
                    f"crosses a lane: `/// @lane handle|service|data|record` above `class {base}` "
                    f"(HOMELANE-design §6). Until it does, capture only the values the body needs.")
                return
            _reject(
                f"'{nm}' (a '{base}') is captured into a cross-lane (background) closure, but '{base}' is "
                f"neither a class of this program nor a native type with a lane kind, so it can't be "
                f"shown safe to cross a lane. Capture a value, or a serialized object.")

        for cap in closure.captures:
            nm = cap.alias or cap.name
            if cap.name == "self":
                _ec = enclosing_type or "the enclosing class"
                if enclosing_type:
                    self._crossing.add_root(enclosing_type, f"`self as {nm}` captured into a cross-lane closure at {where}")
                if self._is_serialized_type(enclosing_type):
                    continue
                _nr = _native_root(enclosing_type) if enclosing_type else None
                if _nr and _native_kind(_nr) in ("value", "record", "service", "data", "handle"):
                    continue
                _reject(
                    f"'self as {nm}' is captured into a cross-lane (background) closure, but the "
                    f"enclosing class '{_ec}' extends {_nr or 'a native type'}, which carries no lane kind, so "
                    f"it is not homed (design §3.4, D17). Capture only the values the body needs. "
                    f"(`yeet build --explain-lanes` lists every class that crosses a lane and why.)")
                continue
            t = self._var_types.get(cap.name)
            if t is None:
                _reject(
                    f"'{nm}' is captured into a cross-lane (background) closure but its type can't "
                    f"be determined, so it can't be shown safe to cross a lane. Capture a value, or "
                    f"a serialized object.")
                continue
            base = t.rstrip('?')
            coll = base.split('#')[0]
            if coll in ("Array", "Set", "Map"):
                # A collection is copied, but its elements may be shared references (ADV-§1
                # High: the Array#Inner crash). Decide by the element type: a value element is a
                # copy; an object element is one capture per element; unknown → can't be shown safe.
                _elem = self._lane_capture_element_type(cap.name, t)
                if _elem is None:
                    _reject(
                        f"'{nm}' is an untyped {coll} captured into a cross-lane (background) "
                        f"closure: its element type is unknown, so it can't be shown safe to cross a lane "
                        f"(an element that is a plain object would be raced on by both lanes). Declare it "
                        f"with an element type (`{coll}#T`), or capture only the values the body needs.")
                    continue
                _e = _elem.rstrip('?')
                if self.receiver_form(_e) == "value" and _e not in self.classes:
                    continue                  # a collection of values: a copy shares nothing
                _check_object(nm, _e, f"the elements of `{nm}` ({coll}#{_e}) are")   # (D17) a user class element is homed; a native-based one goes by its kind
                continue
            if self.receiver_form(base) == "value" and base not in self.classes:
                continue                      # a value: a copy shares nothing
            _check_object(nm, base, f"`{nm}` is")
        return

    def _record_loop_roots(self, closure):
        """ a `loop`-slot handler (onConnection:, onReadable:, …)
        runs on the reactor that owns the socket — the capturing lane at the dark default, a
        worker reactor when connections are sharded (YEET_LANES>0). Not checked (C.3: the lane is
        not static; the home-lane asserts are at runtime), but its object captures are ROOTS of
        the crossing set, so `--explain-lanes` shows what a sharded run would cross."""
        _enc = getattr(self, 'current_class', None) or getattr(self, '_ext_self_type', None)
        _ln = getattr(closure, 'line', '?')
        for _cap in closure.captures:
            if _cap.name == "self":
                if _enc:
                    self._crossing.add_root(_enc, f"`self as {_cap.alias or 'self'}` captured into a loop-lane handler at line {_ln} "
                                                  f"(crosses when connections are sharded, YEET_LANES>0)")
                continue
            _ct = (self._var_types.get(_cap.name) or '').rstrip('?')
            _c = _ct
            if _ct.split('#')[0] in ("Array", "Set", "Map"):
                _c = self._lane_capture_element_type(_cap.name, _ct) or ''
            _c = (_c or '').rstrip('?')
            if _c and _c in self.classes:
                self._crossing.add_root(_c, f"`{_cap.alias or _cap.name}` captured into a loop-lane handler at line {_ln} "
                                            f"(crosses when connections are sharded, YEET_LANES>0)")

    def _rhs_proven_nonnull(self, expr) -> bool:
        """May a `T?` binding assigned `expr` be NARROWED to non-null (its reads emitted as
        `(*x)`)? Narrowing is a codegen decision, not a diagnostic, so it must be sound in
        every mode: a send / property access narrows only when its result is known
        non-nullable by the declared facts (_result_nullable). Everything else that is not
        flagged nullable (a literal, an init, a non-null identifier, `a ?? b`) still does.
        Found by the Life demo: `Int? c = [counts get:k]` on a Map#Int
        narrowed `c`, and `c ?? 0` read `(*c)` of an empty optional."""
        if isinstance(expr, (MessageSend, DotAccess)):
            return not self._result_nullable(expr)
        return True

    def _result_nullable(self, expr) -> bool:
        """Does this (unguarded) send / property access yield a nullable value?
        Consults the nullable-return facts A plumbed: a user method / property
        declared `T?`, or a manifest selector / property the bandolier records
        nullable."""
        reg = getattr(self, '_bandolier', None)
        if isinstance(expr, MessageSend):
            sel = '_'.join(p.selector for p in expr.parts if p.selector)
            if isinstance(expr.receiver, TypeRefExpr):            # static `[Type sel:…]`
                name = expr.receiver.name
                m = self._lookup_method_decl(name, sel)
                if m is not None and m.return_type is not None:
                    return bool(m.return_type.nullable)
                if reg is not None and reg.has_routing(name):
                    return reg.return_is_nullable(name, sel, static=True)
                return False
            recv_type = self._infer_type(expr.receiver)
            if recv_type:
                m = self._lookup_method_decl(recv_type, sel)
                if m is not None and m.return_type is not None:
                    return bool(m.return_type.nullable)
                # Core's Map `get:` / `remove:` (codegen's own ladder, not a manifest route) yield
                # `optional<V>` — a `V?` — for every V (an object V collapses to a nullable pointer).
                if recv_type == "Map" and sel in ("get", "remove"):
                    return True
                # Array `find:` is a `T?` for every T — a value element comes
                # back as optional<T>, an object element as its own nullable pointer.
                if recv_type == "Array" and sel == "find":
                    return True
                if reg is not None and reg.has_routing(recv_type):
                    return reg.return_is_nullable(recv_type, sel)
            return False
        if isinstance(expr, DotAccess):
            recv_type = self._infer_type(expr.receiver)
            prop = expr.property_name
            cp = self._find_computed_property(recv_type, prop)
            if cp is not None:
                cpt = getattr(cp, 'type_annotation', None)
                return bool(cpt and getattr(cpt, 'nullable', False))
            if recv_type in self.classes:
                pd = self._find_property_decl(recv_type, prop)
                if pd is not None and getattr(pd, 'type_annotation', None) is not None:
                    return bool(pd.type_annotation.nullable)
            if reg is not None and recv_type:
                return reg.property_return_is_nullable(recv_type, prop)
            return False
        return False

    # ── null-guard flow narrowing ──────────────────────────────────────────────
    @staticmethod
    def _nullcheck_var(cond):
        """For `x != null` / `x == null` / `null != x` / `null == x`, the
        identifier name `x`; else None."""
        if not isinstance(cond, BinaryOp):
            return None
        l, r = cond.left, cond.right
        if isinstance(l, IdentifierExpr) and isinstance(r, NullLiteral):
            return l.name
        if isinstance(r, IdentifierExpr) and isinstance(l, NullLiteral):
            return r.name
        return None

    def _nonnull_when_true(self, cond) -> set:
        """Names proven non-null when `cond` holds: `x != null`, and &&-chains of
        null checks (`a != null && b != null`)."""
        out = set()
        if isinstance(cond, BinaryOp):
            if cond.op == '&&':
                out |= self._nonnull_when_true(cond.left)
                out |= self._nonnull_when_true(cond.right)
            elif cond.op == '!=':
                v = self._nullcheck_var(cond)
                if v:
                    out.add(v)
        # An optional in a boolean position reads presence (syntax reference, Null
        # Safety), so `if (x)` proves x non-null in the then-block exactly as
        # `if (x != null)` does. (Bool? is already rejected in a boolean position.)
        elif isinstance(cond, IdentifierExpr) and self._var_nullable.get(cond.name, False):
            out.add(cond.name)
        return out

    def _nonnull_when_false(self, cond) -> set:
        """Names proven non-null when `cond` is false: `x == null` (the early-exit
        / else idiom `if (x == null) return;`)."""
        if isinstance(cond, BinaryOp) and cond.op == '==':
            v = self._nullcheck_var(cond)
            if v:
                return {v}
        # `x == null || y == null` false means BOTH were false: both non-null.
        if isinstance(cond, BinaryOp) and cond.op == '||':
            return self._nonnull_when_false(cond.left) | self._nonnull_when_false(cond.right)
        # `if (!x) { return; }` — the early-exit idiom in its presence form.
        if isinstance(cond, UnaryOp) and cond.op == '!' and isinstance(cond.operand, IdentifierExpr) \
                and self._var_nullable.get(cond.operand.name, False):
            return {cond.operand.name}
        return set()

    def _bind_param_nullability(self, name, ann) -> None:
        """Record a parameter binding's nullability (B-1) and whether its C++
        storage is a value optional (`String? s` -> ::std::optional<::std::string>),
        which decides how a null comparison and a narrowed read of it are emitted."""
        nullable = bool(ann is not None and getattr(ann, 'nullable', False))
        self._var_nullable[name] = nullable
        if nullable and self._has_value_storage(self.map_type(ann)):
            self._value_opt_storage.add(name)
        else:
            self._value_opt_storage.discard(name)
        # Audit: a parameter's element type was never
        # recorded, so `[[a at:0] toInt]` on an `(Array#String)a` parameter died at
        # g++ while the same send on an `Array#String` local worked. A typed
        # collection parameter is a concrete vector<T> / map<string,V> like the
        # local, so record it the same way; a plain `Array` parameter clears any
        # entry a previous binding of the same name left behind.
        _tn = getattr(ann, 'name', None) if ann is not None else None
        _et = getattr(ann, 'element_type', '') if ann is not None else ''
        if _tn in ('Array', 'Set') and _et:
            self._array_elem_types[name] = _et
            self._typed_arrays.add(name)
        else:
            self._array_elem_types.pop(name, None)
            self._typed_arrays.discard(name)
        if _tn == 'Map' and _et:
            self._map_value_types[name] = _et
        elif _tn is not None:
            self._map_value_types.pop(name, None)

    def _is_value_optional(self, name) -> bool:
        """Is `name` a binding whose null is tested with `.has_value()` — a nullable
        value type: a Yeet::Core::Value (a nullable primitive / enum, Onevalue phase 2)
        or a ::std::optional<T> (a nullable native value struct)?"""
        return name in self._value_opt_storage

    def nullable_boxes_as_value(self, type_name) -> bool:
        """Is a nullable `type_name?` a Yeet::Core::Value in C++ (Onevalue phase 2)?
        The one predicate (TypeMappingModule.boxes_as_value) for every site."""
        return _types_module.boxes_as_value(self, type_name)

    def value_unbox_cpp(self, type_name) -> str:
        """The C++ type a narrowed read of a `type_name?` Value yields: the bare
        spelling of the primitive or enum (`x.unbox<int64_t>()`). A String is a
        Value nullable or not (phase 3), so its narrowed read is the Value itself."""
        if type_name == "String":
            return VALUE_CPP
        return self._stdlib_type_to_cpp(type_name)

    def value_narrowed_read(self, name, type_name) -> str:
        """The expression that reads nullable-primitive binding `name` once narrowed
        non-null: `name.unbox<T>()`, or `name` itself when the Value IS the type (String)."""
        cpp = self.value_unbox_cpp(type_name)
        return name if cpp == VALUE_CPP else f"{name}.unbox<{cpp}>()"

    @staticmethod
    def _has_value_storage(cpp_type) -> bool:
        """Is `cpp_type` a nullable VALUE storage — a Value or an optional<T> — whose
        null is `::std::nullopt` and whose presence is `.has_value()`?"""
        return cpp_type == VALUE_CPP or cpp_type.startswith("::std::optional<")

    def _test_assert_narrows(self, expr) -> set:
        """null_safety (follow-up 3, assert-narrowing): the names a test assertion
        statement proves non-null for the rest of its block, or an empty set.

        `[self assert:(x != null)]` and `[self assert:(x != null) message:"…"]` in a
        class deriving from YeetTest behave like a guard: YeetTest's `assert:` throws
        TestFailure when the condition is false, so the statement either leaves the
        block or leaves the condition true. Narrowing on it lets a test write

            Row? r = [db queryOne:"…"];
            [self assert:(r != null) message:"a row comes back"];
            [self assert:([r text:"name"] == "x")];        // r is Row here

        without a `guard (r != null);` echo of the assertion on the next line.
        Only the exact YeetTest contract qualifies: the receiver is `self`, the
        class is a YeetTest subclass, and no class on the chain below YeetTest
        redefines `assert:` / `assert:message:` (an override could swallow the
        failure). Everything else stays as it is — a user class with its own
        `assert:` proves nothing to the compiler."""
        if not isinstance(expr, MessageSend) or not isinstance(expr.receiver, SelfExpr) or expr.optional:
            return set()
        sels = [p.selector for p in expr.parts]
        # `yeet test` appends `line:<n>` to a suite's asserts so a
        # failure can say where it is; that form is the same assertion and narrows the same.
        _asserts = (['assert'], ['assert', 'message'], ['assert', 'line'], ['assert', 'message', 'line'])
        if sels not in _asserts:
            return set()
        cls = self.current_class
        decl = self.classes.get(cls) if cls else None
        if decl is None:
            return set()
        # Walk up to YeetTest (class names are namespace-qualified by now, so compare
        # the last segment); any override of the assertion on the way proves nothing.
        _short = lambda n: (n or "").rsplit("::", 1)[-1]
        cur, seen = decl, set()
        while cur is not None and _short(cur.name) != "YeetTest":
            if cur.name in seen:
                return set()
            seen.add(cur.name)
            for m in _iter_instance_methods(cur):
                if m.selector_parts in _asserts:
                    return set()
            cur = self.classes.get(cur.superclass) if cur.superclass else None
        if cur is None:                       # not a YeetTest at all
            return set()
        return self._nonnull_when_true(expr.parts[0].argument)

    def _send_selector_label(self, msg) -> str:
        """A readable selector for a diagnostic: `count` for a unary send,
        `at:` / `insert:at:` for keyword sends."""
        parts = [p.selector for p in msg.parts if p.selector]
        has_args = any(getattr(p, 'argument', None) is not None for p in msg.parts)
        if not parts:
            return "?"
        return (':'.join(parts) + ':') if has_args else parts[0]

    def _why_nullable(self, expr) -> str:
        """A short clause naming WHY `expr` can be null, for diagnostics — so an
        error points at the real source (usually a lookup that can miss, like
        `at:`) instead of reading as though the receiver itself were at fault.
        '' when nothing specific applies."""
        if expr is None:
            return ""
        # A nil-guarded send/access (`[?…]` / `….?x`) is null when its receiver is.
        if getattr(expr, 'optional', False) and isinstance(expr, (MessageSend, DotAccess)):
            return "a nil-guarded access is null when its receiver is null"
        t = self._infer_type(expr)
        tt = f" ('{t}?')" if t else ""
        if isinstance(expr, MessageSend):
            return f"'{self._send_selector_label(expr)}' can return null{tt}"
        if isinstance(expr, DotAccess):
            return f"'{expr.property_name}' can be null{tt}"
        if isinstance(expr, IdentifierExpr):
            return f"'{expr.name}' is nullable{tt}"
        return ""

    def _check_send_to_optional(self, recv_expr, label, node) -> None:
        """Raise a CodeGenError when a message / property access targets an
        unguarded optional receiver (null_safety design B-1, check 1). The caller
        has already established the access itself is not guarded (`.?` / `[?…]`)."""
        if not self._expr_is_nullable(recv_expr):
            return
        t = self._infer_type(recv_expr)
        shown = f"'{t}?'" if t else "an optional"
        why = self._why_nullable(recv_expr)
        # `why` already names the type (e.g. "'at:' can return null ('DataTree?')"),
        # so lead with it to avoid printing the type twice; only fall back to the
        # bare type when there is no specific explanation.
        if why:
            msg = f"'{label}' is sent to a receiver that may be null ({why})"
        else:
            msg = f"'{label}' is sent to {shown}, which may be null"
        # The remedy, tailored to whether this is a message send or a property
        # read, so the operator shown is the one that actually applies.
        if isinstance(node, DotAccess):
            hint = (f"Give it a default by writing  ?? <value>  after the read, or "
                    f"nil-guard it by writing '.?' in place of '.' — the read is "
                    f"skipped (and the whole expression is null) when the receiver "
                    f"is null, e.g.  receiver.?{label}")
        else:
            hint = (f"Give it a default by writing  ?? <value>  after the send, or "
                    f"nil-guard the send by placing '?' right after the opening "
                    f"bracket — '[? … ]' — so it is skipped (yielding null) when the "
                    f"receiver is null, e.g.  [?receiver {label}]")
        raise CodeGenError(
            msg, getattr(node, 'line', None), getattr(node, 'col', None), hint=hint)

    def _extension_method_decl(self, msg):
        """The extension MethodDecl a send reaches (see _extension_lookup), or None."""
        m = getattr(msg, '_yeet_extension', None)
        if m is not None and id(m) in self._ext_by_method:
            return m
        sel = "_".join(p.selector for p in msg.parts if p.selector)
        t = self._infer_type(msg.receiver)
        seen = set()
        while t and t not in seen:
            seen.add(t)
            cands = sorted(((ns, mm) for (ns, tt, ss), mm in self._extensions.items()
                            if tt == t and ss == sel), key=lambda c: c[0])
            if cands:
                own = self._calling_namespace()
                return next((mm for n, mm in cands if n == own), cands[0][1])
            t = self.classes[t].superclass if t in self.classes else None
        return None


    def _get_direct_property_type(self, class_name: str, prop_name: str) -> Optional[str]:
        """Look up a property declared directly on this class only — does not walk inheritance.
        Used for self. enforcement so inherited properties don't trigger false positives."""
        return _get_direct_property_type(self, class_name, prop_name)


    def _collect_property_collection_types(self) -> dict:
        """(class, property) -> (kind, element type) for each untyped Array, Set
        or Map property that its class only ever sets to a typed empty
        collection: `self.p = [Array initWithType:T]`, `[Set initWithType:T]`,
        or `[Map initWithKeys:String withValues:V]`, in any of its methods.
        A property set to two different element types isn't listed. Keyed by
        the declaring class, not the bare property name (issues 2.2, 2.21)."""
        found, conflicts = {}, set()

        def typed_init(v):
            if not (isinstance(v, MessageSend) and isinstance(v.receiver, TypeRefExpr)):
                return None
            sel = [p.selector for p in v.parts if p.selector]
            args = [p.argument for p in v.parts if p.argument is not None]
            if not all(isinstance(a, TypeRefExpr) for a in args):
                return None
            kind = v.receiver.name
            if kind in ("Array", "Set") and sel == ["initWithType"] and len(args) == 1:
                elem = args[0].name
            elif kind == "Map" and sel == ["initWithKeys", "withValues"] and len(args) == 2 \
                    and args[0].name == "String":
                elem = args[1].name
            else:
                return None
            if elem in ("Array", "Set", "Map", "Do"):
                return None
            return kind, elem

        def visit(node, cls, seen):
            if isinstance(node, list):
                for x in node:
                    visit(x, cls, seen)
                return
            if not isinstance(node, (ASTNode, MessagePart)) or id(node) in seen:
                return
            seen.add(id(node))
            if (isinstance(node, Assignment) and isinstance(node.target, DotAccess)
                    and isinstance(node.target.receiver, SelfExpr)):
                ti = typed_init(node.value)
                if ti is not None:
                    owner = cls
                    prop = node.target.property_name
                    while owner in self.classes and self._find_property_decl(
                            owner, prop, inherit=False) is None:
                        owner = self.classes[owner].superclass
                    if owner in self.classes:
                        pd = self._find_property_decl(owner, prop, inherit=False)
                        ta = pd.type_annotation
                        key = (owner, prop)
                        if (ta is not None and ta.name == ti[0] and not ta.element_type
                                and not getattr(pd, 'is_class_const', False)):
                            if key in found and found[key] != ti:
                                conflicts.add(key)
                            found.setdefault(key, ti)
            for v in vars(node).values():
                if isinstance(v, (list, ASTNode, MessagePart)):
                    visit(v, cls, seen)

        for name, decl in self.classes.items():
            visit(decl.members, name, set())
        return {k: v for k, v in found.items() if k not in conflicts}

    def _collect_property_elem_types(self) -> dict:
        """(class, property) -> element type of the Array properties in
        _collect_property_collection_types."""
        return {k: elem for k, (kind, elem) in self._collect_property_collection_types().items()
                if kind == "Array"}

    def _type_inferred_collection_props(self) -> None:
        """Give each property _collect_property_collection_types lists its
        element type, as if it were declared `Array#T` / `Set#T` / `Map#V`: its
        C++ type is then the concrete container (::std::vector<T>, ...) instead
        of one of ::std::any. So a typed Set or Map can be assigned to it
        (issue 2.2a), so can an Array returned by a method (2.2b), and reads
        are typed with no any_cast (2.2c, 2.21, 2.25)."""
        for (owner, prop), (kind, elem) in self._collect_property_collection_types().items():
            pd = self._find_property_decl(owner, prop, inherit=False)
            if pd is not None and pd.type_annotation is not None and not pd.type_annotation.element_type:
                pd.type_annotation.element_type = elem
                pd.type_annotation._inferred_element_type = True

    def _receiver_array_elem(self, recv_node):
        """(element Yeet type or None, is_typed) for an Array receiver: a local
        or parameter (by name), `self.prop`, or `obj.prop` on a program class.
        is_typed means the storage is already a concrete vector<T> (Array#T, or
        a typed local), so no element cast is needed."""
        if isinstance(recv_node, IdentifierExpr):
            name = recv_node.name
            return self._array_elem_types.get(name), name in self._typed_arrays
        if isinstance(recv_node, SelfExpr):
            # closures as objects: inside a HOF body `self` is the receiver
            # array — its element view, recorded by gen_callback_object (bound mode)
            if getattr(self, '_ext_self_type', None) == "Array":
                return tuple(getattr(self, '_ext_self_array_elem', None) or (None, False))
            return None, False
        # The result of a user method declared `(Array#T)`: `[[d allTags] get:0]` is a T
        # (receivers.py already resolves it so; codegen's own inference now agrees).
        if isinstance(recv_node, MessageSend) and not getattr(recv_node, 'optional', False):
            _sel = '_'.join(p.selector for p in recv_node.parts if p.selector)
            _owner = (recv_node.receiver.name if isinstance(recv_node.receiver, TypeRefExpr)
                      else self._infer_type(recv_node.receiver))
            _lookup = getattr(self, '_lookup_method_decl', None)   # receivers.py's _View shares this method without it
            _m = _lookup(_owner, _sel) if (_owner and _lookup) else None
            _rt = getattr(_m, 'return_type', None) if _m is not None else None
            if _rt is not None and getattr(_rt, 'name', None) in ('Array', 'Set') and getattr(_rt, 'element_type', ''):
                return _rt.element_type, True
            # a platform query's declared element type ([r headers] is Array#String; L2)
            _reg = getattr(self, '_bandolier', None)
            if _m is None and _owner and _reg is not None and hasattr(_reg, 'route_element_type'):
                _et = _reg.route_element_type(_owner.rstrip("?").split("::")[-1], _sel)
                if _et:
                    return _et, True     # element_type is set only for a concrete std::vector<T>
            # `[[s split:":"] at:0]` inline: split:/lines/words always yield Strings (the
            # declaration path has recorded that for years; the inline form never got it).
            if _owner == 'String' and _sel in ('split', 'lines', 'words'):
                return 'String', True
            return None, False
        if not isinstance(recv_node, DotAccess):
            return None, False
        prop = recv_node.property_name
        if isinstance(recv_node.receiver, SelfExpr):
            owner = self.current_class
        else:
            owner = self._infer_type(recv_node.receiver)
        if owner in self.classes:
            pd = self._find_property_decl(owner, prop)
            if pd is not None:
                ta = pd.type_annotation
                if ta is not None and ta.name == "Array" and getattr(ta, "element_type", ""):
                    return ta.element_type, True
                cur = owner
                while cur in self.classes:
                    elem = self._prop_elem_types.get((cur, prop))
                    if elem:
                        return elem, False
                    cur = self.classes[cur].superclass
        if isinstance(recv_node.receiver, SelfExpr):
            return self._array_elem_types.get(prop), prop in self._typed_arrays
        return None, False

    def _is_untyped_array_element(self, node) -> bool:
        """True when `node` is an element-access send (`at:` / `get:` / `find:`) on
        an Array whose element type is unknown here — the value such a send yields
        has no known type, so a further send to it can't be resolved and would fall
        through to the `->` default and fail in g++ ("base operand of '->' has
        non-pointer type"). The canonical triggers are
        `[[s split:":"] at:0]` and `[[File list:"."] get:0]`: split: / File list:
        return a bare Array (no element_type). A typed `Array#T` (or a typed local)
        infers a real element type via _receiver_array_elem and never reaches here."""
        if not isinstance(node, MessageSend):
            return False
        if [p.selector for p in node.parts if p.selector] not in (["at"], ["get"], ["find"]):
            return False
        if self._infer_type(node.receiver) != "Array":
            return False
        elem, _is_typed = self._receiver_array_elem(node.receiver)
        return elem is None

    def _receiver_map_value(self, recv_node):
        """Value Yeet type (or None) for a Map receiver: a local/param (by name) in
        `_map_value_types`, or a `self.prop`/`obj.prop` Map property declared Map#V
        (B.5 / L3.7). Mirrors _receiver_array_elem for the value side of get:."""
        if isinstance(recv_node, IdentifierExpr):
            return self._map_value_types.get(recv_node.name)
        if not isinstance(recv_node, DotAccess):
            return None
        prop = recv_node.property_name
        if isinstance(recv_node.receiver, SelfExpr):
            owner = self.current_class
        else:
            owner = self._infer_type(recv_node.receiver)
        if owner in self.classes:
            pd = self._find_property_decl(owner, prop)
            if pd is not None:
                ta = pd.type_annotation
                if ta is not None and ta.name == "Map" and getattr(ta, "element_type", ""):
                    return ta.element_type
        if isinstance(recv_node.receiver, SelfExpr):
            return self._map_value_types.get(prop)
        return None

    def _find_property_decl(self, class_name: str, prop_name: str, inherit: bool = True):
        """The PropertyDecl of a class (or an ancestor), weak/strong blocks included."""
        return _find_property_decl(self, class_name, prop_name, inherit)

    def _get_property_type(self, class_name: str, prop_name: str) -> Optional[str]:
        """Look up the Yeet type of a property on a class, walking the inheritance chain."""
        return _get_property_type(self, class_name, prop_name)


    # ------------------------------------------------------------------
    # Expressions
    # ------------------------------------------------------------------

    def gen_expr_as_string(self, expr: Expression) -> str:
        """Generate an expression guaranteed to be a C++ std::string."""
        return _gen_expr_as_string_original(self, expr)

    def _gen_expr_as_string_original(self, expr: Expression) -> str:
        """Generate an expression guaranteed to be a C++ std::string.

        Use this for function-argument positions where the callee has both
        a const std::string& overload and a bool overload — passing a bare
        string literal (const char*) would be ambiguous and resolve to bool.

        For StringLiteral: wraps in ::std::string("...").
        For everything else: delegates to gen_expr (already typed correctly).
        """
        return _gen_expr_as_string_original(self, expr)


    def gen_expr_as_double(self, expr: Expression) -> str:
        """Generate an expression that must be of C++ type double."""
        return _gen_expr_as_double_original(self, expr)

    def _gen_expr_as_double_original(self, expr: Expression) -> str:
        """Generate an expression that must be of C++ type double.

        If the expression is an integer literal, emit it directly as a
        floating-point literal (14 → 14.0) rather than going through
        (double)(int64_t)14.  For all other expressions, let gen_expr()
        produce the value and cast it if needed — but only if the inferred
        type is Int; Float expressions are already double and need no cast.
        """
        return _gen_expr_as_double_original(self, expr)


    def gen_expr(self, expr: Expression) -> str:
        """Translate a Yeet expression to C++."""
        return _gen_expr_original(self, expr)

    def _gen_expr_original(self, expr: Expression) -> str:
        """Original expression generation implementation."""
        return _gen_expr_original(self, expr)


    # The types a `throw` operand can be PROVEN not to be an exception. (A user class is
    # judged by its superclass chain; anything else — an imported native class, an
    # expression whose type is not known — is left to its declaration.)
    _NOT_THROWABLE = {"String", "Int", "Float", "Bool", "Array", "Map", "Set", "Bytes",
                      "StringBuilder", "MutableString", "Invocation", "TypeRef", "Entry", "Payload"}

    _UNTYPED_ELEMENT_READS = frozenset({"at:", "get:"})

    def _check_object_from_untyped(self, value, want, node, what):
        """, : an element read from an UNTYPED Array is a Value; putting it where a class is required
        (`B b = [a at:0];`, `return [a at:0];` from a method returning B) reached g++ as
        "conversion from 'Value' to non-scalar type 'B'". Refused here, in Yeet terms.
        `want` is the declared type name; only a class of the program is checked."""
        base = (want or "").rstrip("?")
        if base not in self.classes or not isinstance(value, MessageSend):
            return
        sel = "".join(p.selector + (":" if p.argument is not None else "")
                      for p in value.parts if p.selector)
        if sel not in self._UNTYPED_ELEMENT_READS:
            return
        if not self._is_declared_untyped_array(value.receiver):   # typed, inferred, or not ours to judge
            return
        rt = "Array"
        raise CodeGenError(
            f"{what} needs a {base}, and '{sel}' on an untyped {rt} gives an untyped value: "
            f"an untyped {rt} does not remember that its elements are {base} objects.",
            getattr(node, "line", None), getattr(node, "col", None),
            hint=f"give the {rt} its element type where it is declared ({rt}#{base}), "
                 f"and the element comes out as a {base}.")

    def _names_declared_in(self, member) -> frozenset:
        """Every name a method / init / extension-method body can refer to as a bare
        identifier because the member itself declares it: its parameters, its locals
        (every VarDecl, at any depth), `repeat … as i` indexes, `catch:(T)e` bindings,
        match-arm bindings, and the parameters and captures of the closures inside it.
        Deliberately the whole member, with no block scoping or ordering: this set
        answers "is this name declared anywhere here?" for the undeclared-name check
and must never refuse a valid program."""
        import dataclasses as _dc
        names = set()
        # for "read before its declaration": where each local's first VarDecl
        # is, and the names bound some other way (a parameter, a closure parameter, a
        # catch / match / repeat binding) — those are never judged by position.
        var_pos, other = {}, set()
        self._member_var_pos, self._member_other_names = var_pos, other
        # name -> every (type, element type) this member declares it with: the
        # element-type tables are keyed by bare name and outlive a method, so a typed
        # collection is believed only when the member itself declares it, one way.
        colls = {}
        self._member_collections = colls
        self._member_first_line = getattr(member, "line", 0) or (1 << 30)
        seen = set()
        seen_nodes = []
        stack = [member]
        while stack:
            n = stack.pop()
            if n is None or isinstance(n, (str, int, float, bool)):
                continue
            if isinstance(n, (list, tuple)):
                stack.extend(n)
                continue
            if not _dc.is_dataclass(n) or id(n) in seen:
                continue
            seen.add(id(n))
            seen_nodes.append(n)
            tn = type(n).__name__
            if tn in ("VarDecl", "MethodParam"):
                _ta = getattr(n, "type_annotation", None)
                colls.setdefault(n.name, set()).add(
                    (getattr(_ta, "name", None), getattr(_ta, "element_type", "") or "") if _ta is not None else (None, ""))
            if tn == "VarDecl":
                names.add(n.name)
                _pos = (getattr(n, "line", 0) or 0, getattr(n, "col", 0) or 0)
                if _pos[0] <= 0:
                    other.add(n.name)                 # no position: order cannot be judged
                elif n.name not in var_pos or _pos < var_pos[n.name]:
                    var_pos[n.name] = _pos
            elif tn == "MethodParam":
                names.add(n.name); other.add(n.name)
            elif tn == "ClosureExpr":
                names.update(x for x in (n.param_name, n.param2_name) if x)
                other.update(x for x in (n.param_name, n.param2_name) if x)
            elif tn == "CaptureItem":
                names.update(x for x in (n.name, n.alias) if x)
                if n.alias:
                    other.add(n.alias)
            elif tn in ("EnumPattern", "CatchClause"):
                if n.binding:
                    names.add(n.binding); other.add(n.binding)
            elif tn == "RepeatStatement":
                if n.index_name:
                    names.add(n.index_name); other.add(n.index_name)
            for f in _dc.fields(n):
                v = getattr(n, f.name, None)
                if isinstance(v, (list, tuple)) or _dc.is_dataclass(v):
                    stack.append(v)
        names.discard("")
        # Names this member declares as an UNTYPED Array, by annotation (`Array a`,
        # `(Array)a`) and in no other way — the only arrays the untyped-collection
        # diagnostics below may speak about. An un-annotated `const xs = self.items;`
        # has no element type HERE and a real one in C++ (it is `auto`), so "codegen
        # knows no element type" alone must never be read as "untyped".
        untyped, other = set(), set()
        for n in (x for x in seen_nodes if type(x).__name__ in ("VarDecl", "MethodParam")):
            ta = getattr(n, "type_annotation", None)
            if (ta is not None and getattr(ta, "name", "") == "Array"
                    and not getattr(ta, "element_type", "") and not getattr(ta, "nullable", False)
                    and not getattr(n, "is_const", False)):
                untyped.add(n.name)
            elif ta is not None or getattr(n, "is_const", False):
                other.add(n.name)
        self._member_untyped_arrays = frozenset(untyped - other)
        return frozenset(names)

    def _is_declared_untyped_array(self, node) -> bool:
        """`node` is a bare name this member declares as an untyped Array, and nothing
        has given it an element type since (an `Array xs = @[1, 2]` takes one from its
        literal)."""
        if not isinstance(node, IdentifierExpr):
            return False
        if node.name not in getattr(self, '_member_untyped_arrays', ()):
            return False
        try:
            elem, typed = self._receiver_array_elem(node)
        except Exception:
            return False
        return elem is None and not typed

    def _check_declared_name(self, expr):
        """P2-17: `totl + 1` where only `total` is declared. The transpiler did not
        resolve local names, so `yeet check` (and `watch`, and an editor's on-save
        check) said OK and the error arrived from g++ — sometimes naming a C library
        symbol ("did you mean 'tzname'?"). Checked only inside a method, init or
        extension-method body (`_member_names` is None elsewhere), against every name
        the member declares plus everything codegen has typed."""
        declared = getattr(self, '_member_names', None)
        name = expr.name
        if (declared is None or name in declared or name in self._var_types
                or name.startswith("_y") or name in getattr(self, '_method_param_names', ())
                or name in getattr(self, '_do_params', ())
                or name in getattr(self, '_value_type_bindings', ())):
            # declared in this member, but only further down than this read: judged
            # by source position (every `Type name = …` of that name comes later), never by
            # what codegen happens to have typed — `const sv = …` has no recorded type.
            # (This passed the check and the C++ compiler said "was not declared in this scope".)
            _first = getattr(self, '_member_var_pos', {}).get(name)
            _here = (getattr(expr, 'line', 0) or 0, getattr(expr, 'col', 0) or 0)
            # A node parsed out of an interpolation (`$"{[File stem:input]}"`) carries a
            # position inside that fragment — line 1 — not in the file: only a read placed
            # below the member's own first line is judged.
            if (declared is not None and name in declared and _first is not None
                    and _here[0] > getattr(self, '_member_first_line', 1 << 30)
                    and _here < _first
                    and name not in getattr(self, '_member_other_names', ())
                    and not name.startswith("_y")
                    and name not in getattr(self, '_method_param_names', ())
                    and name not in getattr(self, '_do_params', ())
                    and name not in getattr(self, '_value_type_bindings', ())
                    and not _own_os.environ.get("YEET_N3_OFF")):
                _msg = f"'{name}' is used before it is declared"
                _hint = f"move the declaration of '{name}' above this line"
                if _own_os.environ.get("YEET_N3_REPORT"):
                    with open(_own_os.environ["YEET_N3_REPORT"], "a") as _lf:
                        _lf.write("%s\t%s\t%s | %s\n" % (self.current_class, getattr(expr, "line", ""), _msg, _hint))
                else:
                    raise CodeGenError(_msg, getattr(expr, 'line', None), getattr(expr, 'col', None), hint=_hint)
            return
        # A bare name is a value in scope or a type, by lookup (resolve_names.py); this one
        # is neither. One diagnostic for both, offering the nearest of each.
        import difflib as _dl
        near = _dl.get_close_matches(name, sorted(declared | set(self._var_types)), n=1, cutoff=0.6)
        near_t = _dl.get_close_matches(name, sorted(_resolve_names.type_candidates(self) - {name}),
                                       n=1, cutoff=0.7)
        if near and near_t:
            _hint = f"did you mean '{near[0]}', or the type '{near_t[0]}'?"
        elif near:
            _hint = f"did you mean '{near[0]}'?"
        elif near_t:
            _hint = f"did you mean the type '{near_t[0]}'?"
        else:
            _hint = (f"declare it first (Type {name} = …;), write self.{name} for a property, "
                     f"or import the type if it is one.")
        raise CodeGenError(
            f"'{name}' is not declared: this method has no parameter, local or capture of that name, "
            f"and no type is called '{name}'.",
            getattr(expr, 'line', None), getattr(expr, 'col', None), hint=_hint)

    def _check_throw_operand(self, stmt):
        """, : `throw "text";` and `throw 5;` compiled, and
        nothing could catch them — a catch clause names a class and there is no
        catch-all — so the throw could only end the process ("Unhandled unknown
        exception"). The operand of `throw` must be an object of a class: an Exception,
        or any class of the program's own (`catch:(ThatClass)e` catches it)."""
        v = stmt.value
        if isinstance(v, MessageSend) and isinstance(v.receiver, TypeRefExpr):
            return                      # `throw [Thing init…]` — an object
        try:
            t = self._infer_type(v)
        except Exception:
            t = None
        base = (t or "").split("#")[0].rstrip("?")
        what = None
        if type(v).__name__ == "NullLiteral":
            what = "null"
        elif base in self._NOT_THROWABLE or base in self.enums:
            what = f"{'an' if base[:1] in 'AEIOU' else 'a'} {base}"
        if what:
            raise CodeGenError(
                f"`throw` needs an object, and this throws {what}. A catch clause names a "
                f"class, so nothing could catch it and it would end the program. "
                f"Wrap it: throw [Exception initWithMessage:…];",
                stmt.line, stmt.col)

    def gen_throw_expr(self, expr: Expression) -> str:
        """Generate a throw expression."""
        return _gen_throw_expr_original(self, expr)

    def _gen_throw_expr_original(self, expr: Expression) -> str:
        """Generate a throw expression — exception classes are constructed by value."""
        return _gen_throw_expr_original(self, expr)


    def gen_enum_literal(self, expr: EnumLiteral) -> str:
        """Generate construction code for an enum literal."""
        return _gen_enum_literal_original(self, expr)

    def _gen_enum_literal_original(self, expr: EnumLiteral) -> str:
        """Original enum literal generation implementation."""
        return _gen_enum_literal_original(self, expr)


    def _dot_form_user_method(self, expr):
        """The MethodDecl when `recv.name` is the dot form of a no-argument instance
        method of the program's own class (and not a property), else None.

        the guide says a no-argument selector can
        be read in dot form (`nums.count`), and for platform types it can. For a
        user class the access was emitted as a member reference — `b->count` —
        which passed `yeet check` and failed in g++ ("invalid use of non-static
        member function"). It is a send; emit the send.
        """
        if getattr(expr, 'optional', False) or isinstance(expr.receiver, TypeRefExpr):
            return None
        try:
            rt = self.current_class if isinstance(expr.receiver, SelfExpr) else self._infer_type(expr.receiver)
        except CodeGenError:
            return None
        if not rt or rt not in self.classes:
            return None
        name = expr.property_name
        if self._find_property_decl(rt, name) is not None:
            return None
        if self._find_computed_property(rt, name) is not None:
            return None
        m = self._lookup_method_decl(rt, name)
        if m is None or m.params or m.is_class_method:
            return None
        return m

    def _dot_form_as_send(self, expr):
        """The send a dot-form method read stands for — ONE node per dot access, kept on
        it. This used to build a fresh
        MessageSend on every call. The receivers pass caches each expression's type by
        the node's identity (`id(expr)`), and a node that is dropped has its id reused
        by the next one built — so `b.name` could be handed the type cached for `b.me`.
        Which accesses collided depended on the allocator: the suite passed here and
        failed on another machine (`PYTHONMALLOC=malloc` reproduces it). A node that
        lives as long as its dot access has an identity nothing else can take."""
        send = getattr(expr, '_yeet_dot_send', None)
        if send is None or send.receiver is not expr.receiver:
            send = MessageSend(receiver=expr.receiver,
                               parts=[MessagePart(selector=expr.property_name, argument=None)],
                               line=getattr(expr, 'line', None), col=getattr(expr, 'col', None))
            expr._yeet_dot_send = send
        return send

    def gen_dot_access(self, expr: DotAccess) -> str:
        """Generate C++ code for dot access expressions."""
        if (expr is not getattr(self, '_assign_target_node', None)
                and self._dot_form_user_method(expr) is not None):
            # `b.twice` names a method of the program's class — refused, naming
            # the send (it used to be compiled as the send, which is the "voodoo" retired).
            _rt = self.current_class if isinstance(expr.receiver, SelfExpr) else self._infer_type(expr.receiver)
            return _dot_query_refused(self, expr, (_rt or "").split("::")[-1])
        # null_safety B-1: a property access on an unguarded optional receiver is
        # a Yeet error, not a C++ one. The guarded form (`recv.?member`) sets
        # expr.optional and is handled by the optional-dot lowering below.
        if not getattr(expr, 'optional', False):
            self._check_send_to_optional(expr.receiver, expr.property_name, expr)
            self._check_unknown_element_receiver(expr.receiver, f"'.{expr.property_name}' is read", expr)
        # the marker is set by the original BEFORE it renders the receiver, and a receiver that is
        # itself a dot access (`self.world.alive`) re-enters here — so save and restore the outer one.
        _prev_ask = getattr(self, '_dot_hop_read', None)
        self._dot_hop_read = None
        if getattr(self, '_dot_send_hop_node', None) is expr:
            # this access is the receiver of a send that gen_message_send is hopping as a
            # whole: render it against `__yeet_r` and let the enclosing hop carry it
            self._dot_send_hop_node = None
            self._dot_recv_override = "__yeet_r"
            try:
                code = _gen_dot_access_original(self, expr)
            finally:
                self._dot_recv_override = None
                self._dot_hop_read = _prev_ask
            if (expr is not getattr(self, '_assign_target_node', None) and not expr.optional
                    and self._is_weak_property_access(expr)):
                return f"::Yeet::Core::yeet_weak_lock({code})"
            return code
        try:
            code = _gen_dot_access_original(self, expr)
            _ask = getattr(self, '_dot_hop_read', None)
        finally:
            self._dot_hop_read = _prev_ask
        if _ask is not None:
            # a property read of a home-laned object from a cross-lane
            # body is a synchronous call on its lane: the access is re-rendered against `__yeet_r`,
            #   yeet_run_on(stats, ".count", "Stats", [=](const auto& __yeet_r) { return __yeet_r->count; })
            # — inline when same-lane or unhomed, else posted to the home lane and waited for.
            _rt, _prop = _ask
            self._dot_recv_override = "__yeet_r"
            try:
                _inner = _gen_dot_access_original(self, expr)
            finally:
                self._dot_recv_override = None
            code = (f'::Yeet::Core::rt::yeet_run_on({self.gen_expr(expr.receiver)}, '
                    f'".{_prop}", "{_rt}", [=](const auto& __yeet_r) {{ return {_inner}; }})')
        # Reading a weak property (a ::std::weak_ptr, or an optional one for
        # `T?`) yields a shared owner, so it can be compared with null and sent
        # messages like any object reference (issue 2.1). Assignment targets
        # keep the weak reference.
        if (expr is not getattr(self, '_assign_target_node', None) and not expr.optional
                and self._is_weak_property_access(expr)):
            return f"::Yeet::Core::yeet_weak_lock({code})"
        return code

    def _is_weak_property_access(self, expr: DotAccess) -> bool:
        if not getattr(self, '_ownership', None):
            return False
        if isinstance(expr.receiver, SelfExpr):
            if getattr(self, '_ext_self', None) or self.current_method_is_class_method:
                owner = getattr(self, '_ext_self_type', None) if getattr(self, '_ext_self', None) else None
            else:
                owner = self.current_class
        elif isinstance(expr.receiver, TypeRefExpr):
            return False
        else:
            owner = self._infer_type(expr.receiver)
        cur, seen = owner, set()
        while cur in self.classes and cur not in seen:
            seen.add(cur)
            if self._find_property_decl(cur, expr.property_name, inherit=False) is not None:
                return self._prop_ownership(cur, expr.property_name) == "weak"
            cur = self.classes[cur].superclass
        return False

    def _gen_dot_access_original(self, expr: DotAccess) -> str:
        """Original dot access generation implementation."""
        return _gen_dot_access_original(self, expr)


    _optional_counter: int = 0

    def _gen_optional_dot_access(self, expr: DotAccess) -> str:
        """Generate code for ?. null propagation.

        For reference-type properties (shared_ptr): returns the shared_ptr directly
        (null if chain short-circuits). This allows chained ?. to just check !ptr.

        For value-type properties (string, int, etc.): wraps in ::std::optional
        so null is representable.
        """
        return _gen_optional_dot_access(self, expr)

    def _gen_optional_message_send(self, expr) -> str:
        """Generate `[?recv sel:args]` — a nil-guarded send (dual of ?. for the
        bracket-send form). Null receiver short-circuits to null; otherwise the
        send runs and its result is wrapped."""
        return _gen_optional_message_send(self, expr)


    def _member_is_value_only(self, what: str) -> bool:
        """`what` is "'sel' is sent" or "'.prop' is read". True when that member is
        defined only on the scalar value types (String/Int/Float/Bool) in the manifest
        and by no user class, protocol, extension on a class type, or object type."""
        import re as _re
        m = _re.match(r"'(\.?)([^']+)' is", what or "")
        if not m:
            return False
        is_prop, member = bool(m.group(1)), m.group(2)
        reg = getattr(self, '_bandolier', None)
        if reg is None:
            return False
        scalars = ('String', 'Int', 'Float', 'Bool')
        key = member.replace(':', '_').rstrip('_')
        if is_prop:
            on_scalar = any(reg._property_entry(t, member) is not None for t in scalars)
            on_object = any(reg._property_entry(t, member) is not None
                            for t in getattr(reg, 'properties', {}) if t not in scalars)
        else:
            on_scalar = any(reg.routing_entry(t, key) is not None for t in scalars)
            on_object = any(reg.routing_entry(t, key) is not None
                            for t in getattr(reg, 'routing', {}) if t not in scalars)
        if not on_scalar or on_object:
            return False
        for cname in self.classes:
            if is_prop:
                if self._find_property_decl(cname, member) is not None or self._find_computed_property(cname, member) is not None:
                    return False
            elif self._lookup_method_decl(cname, key) is not None:
                return False
        return True

    def _check_unknown_element_receiver(self, recv, what: str, node) -> None:
        """Audit: a send or property read on `[xs at:i]` /
        `[xs get:i]` when nothing says what xs holds. The element is a std::any at
        C++ level and the send took the pointer-dispatch default, so g++ said
        "base operand of '->' has non-pointer type" — or worse, compiled against
        the wrong type. Say it in Yeet, at the site, with the two ways out."""
        if not isinstance(recv, MessageSend) or getattr(recv, 'optional', False):
            return
        sel = '_'.join(p.selector for p in recv.parts if p.selector)
        if sel not in ('at', 'get'):
            return
        coll_type = self._infer_type(recv.receiver)
        if coll_type != 'Array':
            return
        elem, _typed = self._receiver_array_elem(recv.receiver)
        if elem:
            return
        if self._infer_type(recv) is not None:          # a manifest slice typed it
            return
        # An unknown element may still be an object (38 manifest selectors return a
        # bare `Array` of objects — `[zoo childrenAt:k]` holds DataTrees), and the
        # pointer-dispatch default is RIGHT for those. Raise only when the member
        # being used belongs to value types alone — a String/Int/Float/Bool selector
        # or property that no user class and no object type defines — because that
        # is the case that cannot work: a value element is a std::any here.
        if not self._member_is_value_only(what):
            return
        name = recv.receiver.name if isinstance(recv.receiver, IdentifierExpr) else 'the array'
        err = CodeGenError(
            f"{what} on an element of {name!s}, but {name}'s element type is not known: "
            f"it is a plain 'Array', so the compiler cannot type `[{name} {sel}:…]`.",
            getattr(node, 'line', None), getattr(node, 'col', None),
            hint=(f"declare the element type — Array#String {name} — or bind the element to a "
                  f"typed local first:  String s = [{name} {sel}:i];  then use s"))
        # The receivers oracle (tools/receiver_report.py) tolerates exactly
        # this rejection and keeps generating the rest of the program.
        err.untyped_array_element = True
        raise err

    def gen_message_send(self, msg: MessageSend) -> str:
        """Translate a Yeet message send to C++."""
        # null_safety B-1: a message sent to an unguarded optional receiver is a
        # Yeet error, not a raw C++ one. The guarded form (`[?recv sel]`) sets
        # msg.optional and is routed to _gen_optional_message_send before here.
        if not getattr(msg, 'optional', False):
            self._check_send_to_optional(msg.receiver, self._send_selector_label(msg), msg)
            self._check_unknown_element_receiver(msg.receiver, f"'{self._send_selector_label(msg)}' is sent", msg)
            if getattr(self, '_strict_null', False):   # B-2 enforcement, opt-in (deferred rollout)
                self._check_nonnull_params(msg)
            self._check_param_types(msg)                # always on
            self._check_collection_element(msg)         # always on
            self._check_shell_sink(msg)                 # always on
            self._check_slow_matches(msg)               # Core K-2, always on
            self._check_getordefault_null(msg)          # always on
            self._check_sql_injection(msg)              # always on
        # a send whose RECEIVER is a property of a home-laned object, from a
        # cross-lane body — `[t.leaves append:x]`, `[world.cells set:k to:v]`: the whole send runs on
        # the object's lane, against the property itself (`__yeet_r->leaves.push_back(x)`). Wrapping
        # only the read, as did, handed the send a COPY of the collection: the append landed
        # nowhere (found by the D19 adoption probe). The hop target is the ROOT object.
        _tc = getattr(self, '_thread_context', 'ui')
        recv = msg.receiver
        if (_tc in ('background', 'loop') and isinstance(recv, DotAccess) and not getattr(recv, 'optional', False)
                and not isinstance(recv.receiver, (SelfExpr, TypeRefExpr))
                and getattr(self, '_dot_send_hop_node', None) is None):
            _root_t = None
            try:
                _root_t = self._infer_type(recv.receiver)
            except CodeGenError:
                _root_t = None
            if _root_t and (self._is_serialized_type(_root_t) or self._is_data_native(_root_t)):
                _sel = recv.property_name + " " + self._send_selector_label(msg)
                self._note_hop_site(_root_t, "." + _sel, getattr(msg, 'line', None), _tc, "call site")
                self._dot_send_hop_node = recv
                try:
                    _inner = _gen_message_send_original(self, msg)
                finally:
                    self._dot_send_hop_node = None
                return (f'::Yeet::Core::rt::yeet_run_on({self.gen_expr(recv.receiver)}, ".{_sel}", "{_root_t}", '
                        f'[=](const auto& __yeet_r) -> decltype(auto) {{ return ({_inner}); }})')
        # Use extracted message dispatch module with fixes
        try:
            return _gen_message_send_original(self, msg)
        except _RouteArity as _ra:
            # (N-3) the selector's name is routed, but not with this many arguments
            _unary = len(msg.parts) == 1 and msg.parts[0].argument is None
            _shown = "".join(p.selector + ("" if _unary else ":") for p in msg.parts if p.selector)
            _right = _ra.sel_key.replace("_", ":") + (":" if _ra.takes else "")
            try:
                _rt = (self._infer_type(msg.receiver) or _ra.recv_type).rstrip("?").split("::")[-1]
            except Exception:
                _rt = _ra.recv_type
            raise CodeGenError(
                f"'{_rt}' has no method '{_shown}'",
                getattr(msg, "line", None), getattr(msg, "col", None),
                hint=(f"'{_right}' takes {_ra.takes} argument{'s' if _ra.takes != 1 else ''}" if _ra.takes
                      else f"'{_right}' takes no argument"))

    def _check_optional_assign(self, name, target_nullable, rhs_nullable, node) -> None:
        """null_safety B-2: assigning / initialising a non-optional binding from an
        optional value leaks a nullable with no diagnostic. `target_nullable` is
        whether the binding accepts null (declared `T?`, or an untyped `const`)."""
        if getattr(self, '_strict_null', False) and rhs_nullable and not target_nullable:
            why = self._why_nullable(getattr(node, 'value', None))
            msg = f"'{name}' is not optional, but it is assigned a value that may be null"
            if why:
                msg += f" ({why})"
            raise CodeGenError(
                msg, getattr(node, 'line', None), getattr(node, 'col', None),
                hint=(f"Declare '{name}' with a '?' type (e.g. 'T?') and guard its "
                      f"uses, or give it a default:  … ?? <value>"))

    # ── assignment type compatibility (diagnostics handoff §2a) ──────────────
    # A CONSERVATIVE check: an assignment / initialisation is flagged only when
    # both sides' types are known and PROVABLY unrelated — different primitive
    # kinds, two different native types, two user classes with no superclass
    # link, a class that neither declares nor extends into a protocol. Whenever
    # anything is uncertain (an unknown name, an inferred None, a class whose
    # chain climbs into a runtime base, an enum against a number, a protocol
    # target with a native value) the check stays silent and g++ remains the
    # backstop. Without this, every type mismatch leaked as raw C++
    # (`no match for 'operator=' … 'ConsoleStream' and 'ConsoleInputStream'`).
    _PRIMITIVE_KINDS = {"Int": "num", "Float": "num", "Bool": "bool", "String": "string",
                        "Bytes": "bytes", "Array": "array", "Set": "set", "Map": "map"}
    _ANY_TYPES = frozenset({"Object", "Any", "Do", "void"})

    @staticmethod
    def _short_type(t: str) -> str:
        return (t or "").rsplit("::", 1)[-1]

    def _type_kind(self, t):
        """How much the checker knows about type name `t`: a primitive kind,
        'enum', 'protocol', 'class' (a user class), 'native' (a routed / manifest /
        prelude type) — or None when the name is not one it can reason about."""
        if not t:
            return None
        if t in self._PRIMITIVE_KINDS:
            return self._PRIMITIVE_KINDS[t]
        if t in self.enums:
            return "enum"
        if t in self.protocols:
            return "protocol"
        if t in self.classes:
            return "class"
        reg = getattr(self, '_bandolier', None)
        if (t in _NATIVE_SHARED_TYPES or t in _NATIVE_VALUE_TYPES
                or (reg is not None and (t in reg.types or reg.has_routing(t) or reg.has_property(t)))):
            return "native"
        return None

    def _class_conforms(self, cls, proto) -> bool:
        """Does user class `cls` (or an ancestor) declare or extend into `proto`?
        Returns True on any uncertainty (a chain that leaves the user classes)."""
        cur, seen = cls, set()
        while cur and cur not in seen:
            seen.add(cur)
            decl = self.classes.get(cur)
            if decl is None:
                return True                       # climbs into a runtime/UI base: unknown
            if proto in (decl.protocols or []) or proto in self._ext_protocols.get(cur, set()) \
                    or proto in self._ext_protocols.get(self._short_type(cur), set()):
                return True
            cur = decl.superclass
        return False

    def _assignable(self, target, rhs) -> bool:
        """Can a value of type `rhs` be stored in a binding of type `target`?
        True whenever unsure — the caller only raises on a confident False."""
        if not target or not rhs:
            return True
        target, rhs = target.rstrip("?"), rhs.rstrip("?")
        if target == rhs or target in self._ANY_TYPES or rhs in self._ANY_TYPES:
            return True
        # `Array#Int` is an Array for this purpose (: with the `#…` on, the kind
        # was unknown and `return @[1];` from a method returning a class went to C++).
        # Two collections of one kind are never told apart here, whatever they hold.
        target, rhs = target.split("#")[0], rhs.split("#")[0]
        if target == rhs:
            return True
        tk, rk = self._type_kind(target), self._type_kind(rhs)
        if tk is None or rk is None:
            return True
        if tk == "num" and rk == "num":
            # Int -> Float is the one implicit conversion; Float -> Int is not (owner
            # decision, after session 2b: the parameter rule already said so,
            # and a local or property that quietly held a Float in an Int slot was the
            # mirror of the "Float slot holds a Float" quirk).
            return not (target == "Int" and rhs == "Float")
        if tk == "protocol":
            if rk == "class":
                return self._class_conforms(rhs, target)
            return True                           # a native / primitive may conform via `extend`
        if rk == "protocol":
            return True                           # a protocol-typed value into a class: unknowable here
        if tk == "class":
            if rk == "class":                     # subclass -> base
                cur, seen = rhs, set()
                while cur and cur not in seen:
                    seen.add(cur)
                    if cur == target:
                        return True
                    decl = self.classes.get(cur)
                    if decl is None:
                        return True               # chain leaves the user classes: unknown
                    cur = decl.superclass
                return False
            if rk == "native":
                return True                       # a widget base behind a native factory: unknown
            return False                          # a primitive / enum into a class
        if rk == "class":
            # a user class into a native / primitive / enum binding: fine when its chain
            # reaches the target (`class Gadget : Button`) or leaves the user classes
            cur, seen = rhs, set()
            while cur and cur not in seen:
                seen.add(cur)
                if self._short_type(cur) == self._short_type(target):
                    return True
                decl = self.classes.get(cur)
                if decl is None:
                    return True
                cur = decl.superclass
            return False
        if tk == "enum" or rk == "enum":
            if tk == "enum" and rk == "enum":
                return False                             # two different enums
            # an enum paired with a scalar primitive is a confident
            # mismatch — an enum is a distinct value type, not an Int/Float/Bool/String,
            # and C++ would otherwise implicitly convert the enum's backing integer
            # (Int -> enum hits an arbitrary `match` arm; enum -> Int leaks the tag).
            # Enum vs native stays permissive (a routed type is unknowable here).
            other = rk if tk == "enum" else tk
            return other not in ("num", "bool", "string", "bytes")
        if tk == "native" and rk == "native":
            # two native types: related when one derives from the other —
            # `VerticalList` is a `UIElement`, `Button` a `UIControl`. The manifests'
            # base table answers; unknown stays permissive, like everything above.
            # Base -> subtype (a `UIElement` into a `Button`) stays refused: C++ does
            # not convert it either.
            reg = getattr(self, "_bandolier", None)
            up = reg.native_is_subtype(rhs, target) if reg is not None else None
            return True if up is None else bool(up)
        # the rest are primitives and natives: known, named, and different
        return False

    def _coerce(self, cpp_expr, src_type, target_type):
        """Adapt an already-emitted C++ expression `cpp_expr` of Yeet type `src_type` to a
        binding or return of Yeet type `target_type`, at a value crossing. This is the one
        place a boundary conversion is applied; it is the IDENTITY for every type pair but
        the explicit coercions below, so a crossing that compiled before compiles unchanged
        and the regression surface is exactly the coerced pairs.

        Covariance: an Array#T, Set#T or Map#T whose
        element class T conforms to a protocol P is copied element-wise into the expected
        Array#<P>, Set#<P> or Map#<P>. Collections are value types, so the
        upcast copy is sound; C++ will not convert vector<shared_ptr<T>> to
        vector<shared_ptr<P>> on its own (hence the explicit copy). Array#SomeClass stays
        invariant — that case is refused with a clean message, not coerced here. Fires only
        when BOTH element types are statically known; an unknown element yields identity
        (the pre-covariance behaviour)."""
        if cpp_expr is None or not src_type or not target_type:
            return cpp_expr
        s, t = src_type.rstrip("?"), target_type.rstrip("?")
        if s == t:
            return cpp_expr
        kind = s.split("#")[0]
        if kind in self._UPCAST_HELPERS and t.split("#")[0] == kind and "#" in s and "#" in t:
            se, te = s.split("#", 1)[1], t.split("#", 1)[1]
            if se != te and self._type_kind(te) == "protocol" and self._type_kind(se) == "class" \
                    and self._class_conforms(se, te):
                return f"::Yeet::Core::{self._UPCAST_HELPERS[kind]}<{self._cpp_name(te)}>({cpp_expr})"
        return cpp_expr

    # Set#<Protocol> and Map#<Protocol> are covariant by copy too (Map#V
    # names its value type; the key type rides through the helper unchanged).
    _UPCAST_HELPERS = {"Array": "yeet_array_upcast", "Set": "yeet_set_upcast", "Map": "yeet_map_upcast"}

    def _full_coll_type_of(self, expr):
        """The Yeet type of `expr` with a collection's element when statically known
        (Array#Dog, not bare Array), else _infer_type's answer. Best-effort: bare / None on
        any uncertainty, so a caller coerces only when the element is actually known."""
        try:
            base = self._infer_type(expr)
        except Exception:
            return None
        if base and "#" not in base and base in ("Array", "Set", "Map"):
            elem = None
            if isinstance(expr, IdentifierExpr):          # a Map#V records its value type apart
                elem = (self._map_value_types if base == "Map" else self._array_elem_types).get(expr.name)
            if elem:
                return f"{base}#{elem}"
        return base

    def _covariance_check(self, src_type, target_type, node, label):
        """Raise a clean Yeet error for the one invariance case the  decision
        names: an Array#Subclass used where an Array#SuperCLASS is expected. Array#Class is
        invariant (unlike Array#<Protocol>, which _coerce makes covariant), and today this
        leaks a raw g++ error. Scoped to exactly that case — both elements known user
        classes, the source a strict subclass of the target — so element-inference
        uncertainty leaves it silent and g++ stays the backstop (no working program can
        reach it, since it does not compile today)."""
        if not src_type or not target_type:
            return
        s, t = src_type.rstrip("?"), target_type.rstrip("?")
        kind = s.split("#")[0]
        if kind not in self._UPCAST_HELPERS or t.split("#")[0] != kind or "#" not in s or "#" not in t:
            return
        se, te = s.split("#", 1)[1], t.split("#", 1)[1]
        if se == te or self._type_kind(te) != "class" or self._type_kind(se) != "class":
            return
        if self._is_strict_ancestor(te, se):
            # The reason is the  decision itself: Yeet's collections are polymorphic
            # through protocols, not base classes. (The old text, "a shared array would let
            # either name store the wrong element", was wrong: collections are value types.)
            raise CodeGenError(
                f"{label}: a {kind}#{se} can't be used where a {kind}#{te} is expected. "
                f"A collection of a base class only holds that class: a collection that mixes "
                f"related classes is typed by a protocol they share, not by their base class.",
                getattr(node, 'line', None), getattr(node, 'col', None),
                hint=f"declare a protocol that {se} conforms to and use {kind}#<thatProtocol> "
                     f"(it converts by copy), or build a {kind}#{te}")

    def _check_coll_element_result(self, src_full, target_elem, node, label):
        """T1: an Array#X value flowing into an Array#<target_elem> binding or
        return — the crossing a `map:` result makes (the closure's inferred element type X
        vs the declared target element). Refuse ONLY when both element types are known
        scalars and X is a confident mismatch for target_elem (Int->Float widening still
        allowed). Conservative by design: an unknown source element — the common `map:`
        case, since a closure's result element is inferred — is silent, so nothing valid is
        refused (the handoff's "refuse only when the result type is known"). Class/protocol
        element relations are _covariance_check's job, not this."""
        if not src_full or not target_elem or "#" not in src_full:
            return
        if src_full.split("#", 1)[0] != "Array":
            return
        se = src_full.split("#", 1)[1]
        if not se:
            return
        sk, tk = self._type_kind(se.rstrip("?")), self._type_kind(target_elem.rstrip("?"))
        if sk is None or tk is None:
            return
        if sk in ("class", "protocol", "native") or tk in ("class", "protocol", "native"):
            return                                   # covariance/invariance handles these
        if self._assignable(target_elem, se):
            return
        s, t = self._short_type(se.rstrip("?")), self._short_type(target_elem.rstrip("?"))
        hint = ("convert explicitly — [x toInt] truncates, [x rounded] rounds"
                if t == "Int" and s == "Float" else
                f"return {'an' if t[0] in 'AEIOU' else 'a'} {t} from the closure, "
                f"or declare the result as Array#{s}")
        raise CodeGenError(
            f"{label}: this produces an Array#{s}, but an Array#{t} is expected "
            f"(the element {s} can't be stored as {t})",
            getattr(node, 'line', None), getattr(node, 'col', None), hint=hint)

    def _map_result_elem_if_certain(self, value):
        """The element type a `map:` produces, but ONLY when it is CERTAIN: a closure whose
        whole body is `return <literal>` (Int/Float/String/Bool/enum). The literal's type is
        unambiguous and independent of the closure parameter, so refusing on it is zero-risk.
        Any other shape — multiple statements, a non-literal or param-dependent return —
        yields None, so position 5 stays conservative (handoff: "refuse only when the result
        type is known"; the compiler does not otherwise infer a closure's result element)."""
        if not isinstance(value, MessageSend) or len(value.parts) != 1:
            return None
        if value.parts[0].selector != "map":
            return None
        clo = value.parts[0].argument
        if not isinstance(clo, ClosureExpr):
            return None
        body = getattr(clo, "body", None) or []
        if len(body) != 1 or not isinstance(body[0], ReturnStatement):
            return None
        rv = body[0].value
        if not isinstance(rv, (IntLiteral, FloatLiteral, StringLiteral, BoolLiteral, EnumLiteral)):
            return None
        try:
            return self._infer_type(rv)
        except Exception:
            return None

    def _coerce_user_method_args(self, recv_type, selector_parts, arg_nodes, arg_strs):
        """Covariance at the PARAMETER crossing: for a call to a user method,
        upcast each Array#T argument element-wise to a protocol-typed Array#<P> parameter
        (via _coerce) and raise the by-class refuse (via _covariance_check). Identity
        whenever the callee method or a parameter type is unknown — a call that compiled
        before compiles unchanged. `arg_nodes` and `arg_strs` are positional and aligned."""
        if not recv_type or not selector_parts or not arg_strs:
            return arg_strs
        try:
            decl = self._lookup_method_decl(recv_type.rstrip("?"), "_".join(selector_parts))
        except Exception:
            decl = None
        params = getattr(decl, "params", None) if decl is not None else None
        if not params:
            return arg_strs
        out = list(arg_strs)
        for i, node in enumerate(arg_nodes):
            if i >= len(params) or i >= len(out):
                break
            ta = getattr(params[i], "type_annotation", None)
            if ta is not None and getattr(ta, "name", None) in ("Array", "Set", "Map") \
                    and getattr(ta, "element_type", ""):
                tgt = f"{ta.name}#{ta.element_type}"
                src = self._full_coll_type_of(node)
                self._covariance_check(src, tgt, node, f"argument {i + 1}")
                out[i] = self._coerce(out[i], src, tgt)
        return out

    def _check_collection_element(self, msg) -> None:
        """: `[xs append:"s"]` on an Array#Int, `[ages set:"ann" to:[Counter init]]`
        on a Map#Int, `[ss add:c]` on a Set#String — the value must be storable as the
        collection's declared element (_assignable; True whenever unsure). These passed
        the check and failed in C++ ("no matching function for call to 'Map::set_to…'").
        Only a collection whose element type is declared (`Array#T`, a typed local or
        property) is judged, and never by a number against a number (Int / Float follow
        their own conversion rule)."""
        if _own_os.environ.get("YEET_N3_OFF"):
            return
        sel = [p.selector for p in msg.parts if p.selector]
        args = [p.argument for p in msg.parts]
        _MAP_KEYED = (["set", "to"], ["get"], ["remove"], ["containsKey"], ["getOrDefault", "default"])
        if (sel not in (["append"], ["insert", "at"], ["add"]) and sel not in _MAP_KEYED) \
                or any(a is None for a in args):
            return
        try:
            rt = (self._infer_type(msg.receiver) or "").rstrip("?")
        except Exception:
            return
        base = rt.split("#")[0]
        key = None
        if base == "Map" and sel in _MAP_KEYED:
            # a Map is keyed by String — every Map,
            # typed or not — and a conversion is written out ([n toString]), never implied.
            try:
                _k = args[0]
                _kr = getattr(_k, 'receiver', None) if isinstance(_k, (MessageSend, DotAccess)) else None
                _kt = None
                if not isinstance(_k, (NullLiteral, ArrayLiteral, DataTreeLiteral)) and not (
                        _kr is not None and (self._infer_type(_kr) or "").split("#")[0] in ("Array", "Set", "Map")):
                    _kt = self._infer_type(_k)
            except Exception:
                _kt = None
            _kb = (_kt or "").rstrip("?").split("#")[0]
            _kk = self._type_kind(_kb) if _kb else None
            if _kk is not None and _kk != "string" and _kb not in self._ANY_TYPES \
                    and not (_kk in ("class", "protocol", "native") ):
                _n = self._short_type(_kb)
                _text = f"a Map key is a String, and this is {'an' if _n[0] in 'AEIOU' else 'a'} {_n}"
                _hint = ("convert it where it is used: [n toString]" if _kk == "num"
                         else "use a String key (a name or an id)")
                if _own_os.environ.get("YEET_N3_REPORT"):
                    with open(_own_os.environ["YEET_N3_REPORT"], "a") as _lf:
                        _lf.write("%s\t%s\t%s | %s\n" % (self.current_class, getattr(_k, "line", ""), _text, _hint))
                else:
                    raise CodeGenError(_text, getattr(_k, 'line', None) or getattr(msg, 'line', None),
                                       getattr(_k, 'col', None) or getattr(msg, 'col', None), hint=_hint)
            elif _kk == "class" and _kb in self.classes:
                _n = self._short_type(_kb)
                _text = f"a Map key is a String, and this is {'an' if _n[0] in 'AEIOU' else 'a'} {_n}"
                if _own_os.environ.get("YEET_N3_REPORT"):
                    with open(_own_os.environ["YEET_N3_REPORT"], "a") as _lf:
                        _lf.write("%s\t%s\t%s\n" % (self.current_class, getattr(_k, "line", ""), _text))
                else:
                    raise CodeGenError(_text, getattr(_k, 'line', None) or getattr(msg, 'line', None),
                                       getattr(_k, 'col', None) or getattr(msg, 'col', None),
                                       hint="use a String key (a name or an id of the object)")
            if sel != ["set", "to"]:
                return
        recv = msg.receiver
        if isinstance(recv, IdentifierExpr):
            decls = (getattr(self, '_member_collections', None) or {}).get(recv.name) or set()
            if len(decls) != 1:
                return
            (dname, delem), = decls
            if dname != base or not delem:
                return
            declared = delem
        elif isinstance(recv, DotAccess) and isinstance(recv.receiver, SelfExpr) and self.current_class in self.classes:
            pd = self._find_property_decl(self.current_class, recv.property_name)
            ta = getattr(pd, "type_annotation", None) if pd is not None else None
            if ta is None or ta.name != base or not getattr(ta, "element_type", "") \
                    or getattr(ta, "_inferred_element_type", False):
                return
            declared = ta.element_type
        else:
            return
        if base == "Array" and sel in (["append"], ["insert", "at"]) or base == "Set" and sel == ["add"]:
            elem, arg = declared, args[0]
        elif base == "Array" and sel == ["set", "to"]:
            # `[xs set:0 to:v]` on an Array#T — arg[0] is the index,
            # arg[1] the element. Previously only append/insert/add were element-checked,
            # so a wrong-typed `set:to:` element flowed straight to the bare slot.
            elem, arg = declared, args[1]
        elif base == "Map" and sel == ["set", "to"]:
            elem, key, arg = declared, args[0], args[1]
        else:
            return
        if not elem:
            return
        label = "_".join(sel).replace("_", ":") + ":"

        def _known(node):
            """The inferred type of an argument, when it is evidence (see _check_assign_types)."""
            if node is None or isinstance(node, (NullLiteral, ArrayLiteral, DataTreeLiteral)):
                return None
            try:
                recv = getattr(node, 'receiver', None) if isinstance(node, (MessageSend, DotAccess)) else None
                if recv is not None and (self._infer_type(recv) or "").split("#")[0] in ("Array", "Set", "Map"):
                    return None
                return self._infer_type(node)
            except Exception:
                return None

        def _refuse(text, hint, node):
            if _own_os.environ.get("YEET_N3_REPORT"):
                with open(_own_os.environ["YEET_N3_REPORT"], "a") as _lf:
                    _lf.write("%s\t%s\t%s | %s\n" % (self.current_class, getattr(node, "line", ""), text, hint))
                return
            raise CodeGenError(text, getattr(node, 'line', None) or getattr(msg, 'line', None),
                               getattr(node, 'col', None) or getattr(msg, 'col', None), hint=hint)

        at = _known(arg)
        if at:
            ek, ak = self._type_kind(elem.rstrip("?").split("#")[0]), self._type_kind(at.rstrip("?").split("#")[0])
            if ek is not None and ak is not None and not (ek == "num" and ak == "num") \
                    and not self._assignable(elem, at):
                e, a = self._short_type(elem.rstrip("?")), self._short_type(at.rstrip("?"))
                _refuse(f"'{label}' on {'an' if base[0] in 'AEIOU' else 'a'} {base}#{e} takes "
                        f"{'an' if e[0] in 'AEIOU' else 'a'} {e}, and this is {'an' if a[0] in 'AEIOU' else 'a'} {a}",
                        f"pass {'an' if e[0] in 'AEIOU' else 'a'} {e}, or declare the collection as {base}#{a.split('#')[0]}",
                        arg)

    def _is_strict_ancestor(self, base, cls) -> bool:
        """Is user class `base` a (transitive) superclass of user class `cls`?"""
        cur, seen = self.classes.get(cls), set()
        while cur is not None and cur.superclass and cur.superclass not in seen:
            seen.add(cur.superclass)
            if cur.superclass == base:
                return True
            cur = self.classes.get(cur.superclass)
        return False

    def _check_assign_types(self, name, target_type, value, node) -> None:
        """Raise when `value` (an expression) provably cannot be stored in a binding
        of `target_type` (see _assignable). Skips the literal null (nullability is
        _check_optional_assign's job) and anything whose type cannot be inferred."""
        if value is None or isinstance(value, NullLiteral) or not target_type:
            return
        # A collection literal initialises any collection (`Set#Int ids = @[];` is emitted
        # as the declared type), so it proves nothing about compatibility.
        if isinstance(value, (ArrayLiteral, DataTreeLiteral)) and \
                self._PRIMITIVE_KINDS.get(target_type.rstrip("?")) in ("array", "set", "map"):
            return
        try:
            # An element read from a collection (`[parts at:i]`, `[m get:k]`, `xs.first`)
            # is typed from the element-type table, which is keyed by the collection's
            # bare NAME — two same-named collections in different scopes can mislead it
            # (a real false positive the sweep found). Not evidence; skip.
            recv = getattr(value, 'receiver', None) if isinstance(value, (MessageSend, DotAccess)) else None
            if recv is not None and self._infer_type(recv) in ("Array", "Set", "Map"):
                return
            rhs = self._infer_type(value)
        except Exception:                          # inference is best-effort; never let it raise here
            return
        if self._assignable(target_type, rhs):
            return
        t, r = self._short_type(target_type.rstrip("?")), self._short_type(rhs.rstrip("?"))
        if t == "Int" and r == "Float":
            raise CodeGenError(
                f"cannot assign a Float to '{name}', which is Int: there is no implicit Float -> Int truncation",
                getattr(node, 'line', None), getattr(node, 'col', None),
                hint=f"convert explicitly — [x toInt] truncates, [x rounded] rounds — or declare '{name}' as Float")
        if self._type_kind(target_type.rstrip("?")) == "class" and self._is_strict_ancestor(rhs.rstrip("?"), target_type.rstrip("?")):
            why = (f"'{r}' is a base class of '{t}': a base-typed value cannot be stored in a "
                   f"'{t}' binding (there is no implicit downcast)")
        else:
            why = f"'{r}' and '{t}' are unrelated types (no subclass or protocol link)"
        if name == "the return value":
            raise CodeGenError(
                f"cannot return '{r}' from a method that returns '{t}'",
                getattr(node, 'line', None), getattr(node, 'col', None),
                hint=f"{why}. Return a '{t}', or declare the method as returning '{r}'.")
        raise CodeGenError(
            f"cannot assign '{r}' to '{name}', which is '{t}'",
            getattr(node, 'line', None), getattr(node, 'col', None),
            hint=f"{why}. Assign a '{t}' here, or declare '{name}' as '{r}'.")

    def _check_element_assignable(self, elem_type, value, where, node) -> None:
        """T1: a value crossing into a bare typed slot whose target is a
        declared *element* or *field* type — an `Array#T` literal element, an `Array#T`
        `set:to:` element, or an enum payload field `{ f: v }`. Raise a clean Yeet error
        when `value` provably cannot be stored as `elem_type` (via _assignable, which
        allows the one Int -> Float widening and is True whenever unsure, so nothing
        valid is refused). `where` names the slot for the message (e.g. "Array#String",
        "field 'name'"). Silent for null (nullability is checked elsewhere), for a
        collection/data literal (it adapts to any target), and for an element read from a
        collection (its inferred type is keyed by the collection name and can mislead —
        the same false-positive guard _check_assign_types uses)."""
        if not elem_type or value is None or isinstance(value, NullLiteral):
            return
        if isinstance(value, (ArrayLiteral, DataTreeLiteral)):
            return
        try:
            recv = getattr(value, 'receiver', None) if isinstance(value, (MessageSend, DotAccess)) else None
            if recv is not None and (self._infer_type(recv) or "").split("#")[0] in ("Array", "Set", "Map"):
                return
            at = self._infer_type(value)
        except Exception:
            return
        if not at or self._assignable(elem_type, at):
            return
        e, a = self._short_type(elem_type.rstrip("?")), self._short_type(at.rstrip("?"))
        if e == "Int" and a == "Float":
            hint = "convert explicitly — [x toInt] truncates, [x rounded] rounds"
        elif self._type_kind(elem_type.rstrip("?")) == "enum" or self._type_kind(at.rstrip("?")) == "enum":
            hint = f"an enum is its own type — use one of {e}'s cases, not {'an' if a[0] in 'AEIOU' else 'a'} {a}" \
                if self._type_kind(elem_type.rstrip("?")) == "enum" else \
                f"an enum is its own type, not {'an' if e[0] in 'AEIOU' else 'a'} {e}"
        else:
            hint = f"store {'an' if e[0] in 'AEIOU' else 'a'} {e} here, or change the declared type"
        raise CodeGenError(
            f"{where} can't hold {'an' if a[0] in 'AEIOU' else 'a'} {a} (it holds "
            f"{'an' if e[0] in 'AEIOU' else 'a'} {e})",
            getattr(node, 'line', None), getattr(node, 'col', None), hint=hint)

    def _check_optional_condition(self, cond, node) -> None:
        """`if (optional)` is a defined truthiness in Yeet (present ⇒ truthy; see
        Yeet.Core/tests/NullCoalBoolTests), so an optional condition is not an
        error in general. The one exception is a `Bool?`: there the presence
        reading and the value reading differ, and the value is what every reader
        expects — `if ([?tree hasKey:k])` is true for a present `false`, and
        `![?tree hasKey:k]` is "is null", not "is false". That shape silently
        inverted twelve of the CLI's lock-file paths (imports v0.14 record), so
        a `Bool?` in a boolean position is an error pointing at `?? false`.
        An `&&` / `||` chain is checked leaf by leaf (the statement emitters
        flatten such a chain without going through the BinaryOp codegen)."""
        if isinstance(cond, BinaryOp) and cond.op in ('&&', '||'):
            self._check_optional_condition(cond.left, cond)
            self._check_optional_condition(cond.right, cond)
            return
        self._check_optional_bool(cond, node, "a condition")
        self._check_truth_value(cond, node, "a condition")

    def _check_truth_value(self, expr, node, where: str) -> None:
        """A number read as a truth value — `if (n)`, `!f`, `n && …` — is an error
. The two carriers disagreed on what it meant (a
        Value tests non-null, a raw int64_t / double tests non-zero) and neither was a
        stated Yeet rule; the stated one is now: a condition is a Bool. Known
        non-nullable Int / Float only; an optional keeps its presence reading."""
        if expr is None or self._expr_is_nullable(expr):
            return
        # A binding DECLARED optional keeps its presence reading even on a path where
        # flow narrowing has proven it present (`if (a != null) { … a ? x : y … }`):
        # the test still says "is a present", which is what the reader wrote.
        if isinstance(expr, IdentifierExpr) and self._var_nullable.get(expr.name, False):
            return
        t = self._infer_type(expr)
        if t not in ("Int", "Float"):
            return
        name = expr.name if isinstance(expr, IdentifierExpr) else "the expression"
        raise CodeGenError(
            f"{where} is {'an' if t == 'Int' else 'a'} {t}, not a Bool: a number is not a truth value in Yeet",
            getattr(node, 'line', None), getattr(node, 'col', None),
            hint=f"compare it — ({name} != 0) or ({name} > 0) — so the test says what it means")

    def _check_optional_bool(self, expr, node, where: str) -> None:
        """A `Bool?` used where a Bool is read (a condition, the operand of `!`,
        `&&` or `||`) is an error: coalesce it first (`… ?? false`), or test
        for null explicitly (`… == null`)."""
        if expr is None or not self._expr_is_nullable(expr):
            return
        t = self._infer_type(expr)
        if t is None or t.rstrip("?") != "Bool":
            return
        why = self._why_nullable(expr)
        msg = f"{where} reads a 'Bool?' as a Bool: a present `false` is truthy here (the optional is present)"
        if why:
            msg += f" ({why})"
        raise CodeGenError(
            msg, getattr(node, 'line', None), getattr(node, 'col', None),
            hint="write  … ?? false  (or ?? true) to read the Bool's value, or compare with null to test presence")

    def _check_optional_return(self, value, node) -> None:
        """null_safety B-2: `return <optional>` from a method whose declared return
        type is a non-optional `T` leaks a nullable with no diagnostic — g++ later
        rejects it in its own terms ("cannot convert 'T?' to 'T' in return"). The
        same gap as _check_optional_assign, but for the return sink (the migration
        of `[?recv sel]` guards produced `return [?pkgs hasKey:ns]` into a `(Bool)`
        method). The caller excludes `return self` and block-local returns inside a
        closure (where current_return_type is the method's, not the block's)."""
        if not getattr(self, '_strict_null', False):
            return
        rt = getattr(self, 'current_return_type', None)
        if rt is None or getattr(rt, 'name', None) == 'void':
            return
        if getattr(rt, 'nullable', False):
            return
        if self._expr_is_nullable(value):
            why = self._why_nullable(value)
            msg = (f"this returns a value that may be null, but the method's return "
                   f"type '{rt.name}' is not optional")
            if why:
                msg += f" ({why})"
            raise CodeGenError(
                msg, getattr(node, 'line', None), getattr(node, 'col', None),
                hint=(f"Declare the return type '{rt.name}?', or return a default:  "
                      f"return … ?? <value>"))

    def _check_nonnull_params(self, msg) -> None:
        """null_safety B-2 (design §5 check 2): a nullable argument passed where
        the parameter is a non-null `T` is a CodeGenError. Applies to user-class
        methods, whose parameter nullability is in the AST
        (`MethodParam.type_annotation.nullable`); manifest selectors carry no
        per-parameter nullability, so they are not checked here."""
        sel = '_'.join(p.selector for p in msg.parts if p.selector)
        recv_type = (msg.receiver.name if isinstance(msg.receiver, TypeRefExpr)
                     else self._infer_type(msg.receiver))
        if not recv_type:
            return
        m = self._lookup_method_decl(recv_type, sel)
        if m is None:
            return
        label = self._send_selector_label(msg)
        args = [p.argument for p in msg.parts if getattr(p, 'argument', None) is not None]
        for arg, param in zip(args, m.params):
            ta = getattr(param, 'type_annotation', None)
            if ta is not None and not getattr(ta, 'nullable', False) and self._expr_is_nullable(arg):
                why = self._why_nullable(arg)
                amsg = (f"parameter '{param.name}' of '{label}' expects a non-null "
                        f"'{ta.name}', but the argument may be null")
                if why:
                    amsg += f" ({why})"
                raise CodeGenError(
                    amsg, getattr(arg, 'line', None), getattr(arg, 'col', None),
                    hint=(f"Make the parameter optional ('{ta.name}?') if it should "
                          f"accept null, or pass a default:  … ?? <value>"))

    # the scalar types whose values C++ would
    # silently convert into one another at a call. Yeet checks them itself; the one
    # implicit conversion allowed is the widening Int -> Float.
    _A3_SCALARS = frozenset({"Int", "Float", "Bool", "String"})

    def _lookup_init_decl(self, type_name, sel):
        """The InitDecl for selector `sel` on `type_name` (walking the superclass
        chain), or None. Inits are not MethodDecls, so _lookup_method_decl misses them."""
        cls = type_name
        seen = set()
        while cls and cls in self.classes and cls not in seen:
            seen.add(cls)
            def _iter(members):
                for m in members:
                    if isinstance(m, InitDecl):
                        yield m
                    elif isinstance(m, VisibilityBlock):
                        yield from _iter(m.members)
            for m in _iter(self.classes[cls].members):
                if '_'.join(m.selector_parts) == sel:
                    return m
            cls = self.classes[cls].superclass
        return None

    def _check_param_types(self, msg) -> None:
        """: message arguments were type-checked by g++'s overload
        resolution, not by Yeet — so [a takesInt:3.7] passed 3, [a takesBool:"false"]
        passed true (pointer-to-bool), [a takesInt:true] passed 1, and a String
        where an Int is expected surfaced as a C++ conversion error. For a user
        method or initialiser whose parameter types are in the AST, an argument of a
        different scalar type (Int/Float/Bool/String) is a Yeet error at the send.
        The one implicit conversion kept is the widening Int -> Float. Arguments
        whose type inference cannot see, and class/protocol-typed parameters, are
        left to the existing checks; manifest (native) selectors are not checked
        here, their routing already renders by declared type."""
        sel = '_'.join(p.selector for p in msg.parts if p.selector)
        if isinstance(msg.receiver, TypeRefExpr):
            recv_type = msg.receiver.name
        elif isinstance(msg.receiver, SuperExpr):
            cur = self.classes.get(self.current_class) if self.current_class else None
            recv_type = cur.superclass if cur is not None else None
        else:
            recv_type = self._infer_type(msg.receiver)
        if not recv_type or recv_type not in self.classes:
            return
        m = self._lookup_method_decl(recv_type, sel)
        if m is None and sel.startswith("init"):
            m = self._lookup_init_decl(recv_type, sel)
        if m is None:
            return
        args = [p.argument for p in msg.parts if getattr(p, 'argument', None) is not None]
        if len(args) != len(m.params):
            return
        label = self._send_selector_label(msg)
        for arg, param in zip(args, m.params):
            ta = getattr(param, 'type_annotation', None)
            want = getattr(ta, 'name', None) if ta is not None else None
            got = self._infer_type(arg)
            self._check_scalar_arg(want, got, where=f"parameter '{param.name}' of '{label}'",
                                   arg=arg, node=msg)

    # / #5: the routes that hand a String to
    # `/bin/sh -c` — shell: and shellCapture: (popen). The manifest marks them
    # DANGER; exec:stdout:stderr: runs a program with no shell (argv), so it is
    # not a sink and is the safe alternative. This mirrors that list so the build
    # can say so at the send. A plain string literal is the one shape that cannot
    # carry injected input; anything else — an interpolation (`$"ls {dir}"`, the
    # classic), a variable, a concatenation — gets a warning, never an error (the
    # calls are still legal).
    _SHELL_SINKS = frozenset({("OS", "shell:"), ("OS", "shellCapture:")})

    # the injection lints accepted exactly one shape as
    # safe — a string literal written at the call. `String sql = b ? "SELECT 1" :
    # "SELECT 2"; [db query:sql]` was reported as "SQL built from a value built at run
    # time", though no value is spliced in anywhere. A warning that fires on safe code
    # teaches people to silence it. So: text is CONSTANT when it is a literal, a ternary
    # or a concatenation of constant text, or a local of this method whose EVERY
    # assignment — anywhere in the method, in any order, loops and blocks included — is
    # constant text. An assignment may mention the local itself (`q = q ++ "…"`). A parameter, a property, a message result or an interpolation is
    # not, and neither is a local that anything else is ever assigned to.
    # Used by the SQL lint and —, — the shell lint too: one
    # rule for both (P2). test_warnings.py [4] pins it for the shell sinks.
    def _is_constant_text(self, expr, _seen=None) -> bool:
        if isinstance(expr, StringLiteral):
            return True
        if isinstance(expr, TernaryExpr):
            return (self._is_constant_text(expr.true_val, _seen)
                    and self._is_constant_text(expr.false_val, _seen))
        if isinstance(expr, BinaryOp) and expr.op in ("++", "+"):
            return self._is_constant_text(expr.left, _seen) and self._is_constant_text(expr.right, _seen)
        if isinstance(expr, IdentifierExpr):
            body = getattr(self, '_current_method_body', None)
            if body is None:
                return False
            _seen = _seen or set()
            if expr.name in _seen:
                # `q = q ++ " WHERE day = ?"`: the name appears in its own assignment.
                # It is already being checked — every one of its assignments must pass —
                # so here it may be taken as constant: text can only enter the chain
                # through something that is not a name under examination, and each of
                # those is checked. (This returned False, which made the commonest way
                # of building a query in steps warn.)
                return True
            _seen = _seen | {expr.name}
            declared = False
            for node in self._walk_ast(body):
                if isinstance(node, VarDecl) and node.name == expr.name:
                    if node.value is None or not self._is_constant_text(node.value, _seen):
                        return False
                    declared = True
                    continue
                tgt = getattr(node, 'target', None)
                if isinstance(tgt, IdentifierExpr) and tgt.name == expr.name:
                    # a plain assignment of constant text keeps it constant; anything
                    # else that writes the name (a compound assignment, …) does not
                    if type(node).__name__ != "Assignment" or not self._is_constant_text(node.value, _seen):
                        return False
            return declared
        return False

    @staticmethod
    def _walk_ast(root):
        """Every AST node under `root` (a node or a list of nodes), depth first."""
        import dataclasses as _dc
        stack = [root]
        while stack:
            n = stack.pop()
            if isinstance(n, (list, tuple)):
                stack.extend(n)
            elif _dc.is_dataclass(n) and not isinstance(n, type):
                yield n
                for f in _dc.fields(n):
                    v = getattr(n, f.name, None)
                    if isinstance(v, (list, tuple)) or (_dc.is_dataclass(v) and not isinstance(v, type)):
                        stack.append(v)

    def _check_shell_sink(self, msg) -> None:
        if not isinstance(msg.receiver, TypeRefExpr):
            return
        sel = self._send_selector_label(msg)
        if (msg.receiver.name, sel) not in self._SHELL_SINKS:
            return
        arg = next((p.argument for p in msg.parts if getattr(p, 'argument', None) is not None), None)
        if arg is None or self._is_constant_text(arg):
            return
        what = ("an interpolated string" if isinstance(arg, InterpolatedString)
                else "a value built at run time")
        self._warn(getattr(arg, 'line', None) or getattr(msg, 'line', None),
                   f"[OS {sel}] runs its argument through /bin/sh -c, and this one is {what}: "
                   f"any shell metacharacter in it is a command injection",
                   hint="pass a literal, or use Process (argv — no shell): "
                        "[Process run:@[\"cmd\", arg1, arg2]]")

    # ── [String matches:] with a pattern that is slow on long input (Core K-2) ──────
    # One search of the regex engine is linear, but matches: finds EVERY match, and some
    # patterns make each of them read to the end of the input (`\\d+x|\\d` on a run of
    # digits): quadratic. The owner left the engine alone and asked for the
    # build to say so. regex_lint tries a literal pattern on a few synthetic inputs and
    # reports the ones whose work quadruples when the input doubles. A warning, never an
    # error; a literal receiver is skipped (short and written by the programmer); a
    # pattern built at run time cannot be examined.
    # A string that comes straight from one of these sends — or from a local variable
    # initialised with one, in the same method — is called out in the message: it is
    # input the program does not control the length of.
    _READ_SELECTORS = frozenset({"body", "stdout", "stderr", "shellCapture:", "environment:"})

    def _read_source_of(self, expr, depth=0):
        """`[recv readLine]`-like text for the read `expr` comes from, or None. Follows
        receivers (`[[s readLine] trimmed]`) and one local variable."""
        if expr is None or depth > 6:
            return None
        if isinstance(expr, MessageSend):
            sel = self._send_selector_label(expr)
            if sel.startswith(("read", "receive", "recv")) or sel in self._READ_SELECTORS:
                recv = expr.receiver
                name = getattr(recv, 'name', None) or "…"
                return f"[{name} {sel}]"
            return self._read_source_of(expr.receiver, depth + 1)
        if isinstance(expr, IdentifierExpr) and self._current_method_body is not None:
            init = self._local_initialiser(self._current_method_body, expr.name)
            if init is not None and init is not expr:
                return self._read_source_of(init, depth + 1)
        return None

    def _local_initialiser(self, node, name, _depth=0):
        """The expression a local `name` is declared with or last assigned in `node`."""
        if node is None or _depth > 40:
            return None
        found = None
        items = node if isinstance(node, (list, tuple)) else [node]
        for item in items:
            if isinstance(item, VarDecl) and item.name == name and item.value is not None:
                found = item.value
            elif isinstance(item, Assignment) and isinstance(item.target, IdentifierExpr) and item.target.name == name:
                found = item.value
            elif hasattr(item, '__dict__') and not isinstance(item, Expression):
                for child in vars(item).values():
                    if isinstance(child, (list, tuple)) or (hasattr(child, '__dict__') and not isinstance(child, Expression)):
                        inner = self._local_initialiser(child, name, _depth + 1)
                        if inner is not None:
                            found = inner
        return found

    def _check_slow_matches(self, msg) -> None:
        if self._send_selector_label(msg) != "matches:":
            return
        arg = next((p.argument for p in msg.parts if getattr(p, 'argument', None) is not None), None)
        if not isinstance(arg, StringLiteral) or isinstance(msg.receiver, StringLiteral):
            return
        if isinstance(msg.receiver, IdentifierExpr) and self._current_method_body is not None:
            # a local that only ever holds a literal is as short and as trusted as one
            if isinstance(self._local_initialiser(self._current_method_body, msg.receiver.name), StringLiteral):
                return
        cache = self.__dict__.setdefault('_slow_matches_cache', {})
        if arg.value not in cache:
            try:
                from . import regex_lint
                cache[arg.value] = regex_lint.describe(arg.value)
            except Exception:
                cache[arg.value] = None          # the lint must never break a build
        why = cache[arg.value]
        if not why:
            return
        source = self._read_source_of(msg.receiver)
        shown = arg.value if len(arg.value) <= 48 else arg.value[:45] + "…"
        tail = (f"; the string matched here comes from {source}, whose length the program does not control"
                if source else "")
        self._warn(getattr(arg, 'line', None) or getattr(msg, 'line', None),
                   f"[String matches:] with the pattern \"{shown}\" can be very slow on long input: {why}{tail}",
                   hint="limit the string's length before matching, or rewrite the pattern so that no part of it "
                        "can read far past a shorter match")

    def _check_getordefault_null(self, msg) -> None:
        """: `[m getOrDefault:k default:null]` on a Map whose value is a
        non-optional reference type returns a non-optional V, but a null default makes it null —
        an uncatchable nil access on the next send. Reject the null default; the author wants
        `get:` (which returns V? and is guarded) or a real default."""
        sel = '_'.join(p.selector for p in msg.parts if p.selector)
        if sel != 'getOrDefault_default':
            return
        default_arg = None
        for p in msg.parts:
            if p.selector == 'default':
                default_arg = p.argument
        if not isinstance(default_arg, NullLiteral):
            return
        vt = self._receiver_map_value(msg.receiver)
        if not vt:
            return
        base = vt[:-1] if vt.endswith('?') else vt
        if vt.endswith('?') or not self.is_ref_type(base):
            return   # an optional value, or a non-reference value (0/""/false default), is fine
        raise CodeGenError(
            f"[… getOrDefault:… default:null] on a Map of non-optional '{base}' returns a "
            f"non-optional '{base}', but the null default makes the result null — using it is a "
            f"null send (a NullReferenceException at run time). Use [m get:key] (it returns '{base}?', then guard it with "
            f"?? or a null check), or pass a non-null default.",
            getattr(msg, 'line', None), getattr(msg, 'col', None))

    # the SQLite sinks whose first argument is raw SQL. A string
    # literal cannot carry injected input; an interpolation / concatenation / variable can.
    _SQL_SINKS = frozenset({"query", "query_params", "exec", "exec_params",
                            "queryOne", "queryOne_params"})

    def _check_sql_injection(self, msg) -> None:
        """Warn (never error) when a DB query/exec is built from a non-literal SQL string —
        mirrors the [OS exec:] shell-injection lint. Parameterised APIs (`… params:@[…]`)
        are the safe path, so point at them."""
        recv_type = self._infer_type(msg.receiver)
        if recv_type != "DB":
            return
        sel = '_'.join(p.selector for p in msg.parts if p.selector)
        if sel not in self._SQL_SINKS:
            return
        arg = next((p.argument for p in msg.parts if getattr(p, 'argument', None) is not None), None)
        if arg is None or self._is_constant_text(arg):
            return
        what = ("an interpolated string" if isinstance(arg, InterpolatedString)
                else "a value built at run time")
        self._warn(getattr(arg, 'line', None) or getattr(msg, 'line', None),
                   f"[db {self._send_selector_label(msg)}] builds SQL from {what}: any value "
                   f"spliced into it can change the query (SQL injection)",
                   hint="use the parameterised form — [db query:\"… WHERE x = ?\" params:@[value]] "
                        "— so values are bound, never interpreted as SQL")

    _A3_ARG_FIX = {
        ("Int", "Float"):   "pass an Int — e.g. [x toInt] (truncates), [x rounded], [x floor] or [x ceiling]",
        ("Int", "Bool"):    "pass an Int — e.g. (flag ? 1 : 0)",
        ("Int", "String"):  "parse it first — e.g. [s toInt]",
        ("Float", "Bool"):  "pass a Float — e.g. (flag ? 1.0 : 0.0)",
        ("Float", "String"): "parse it first — e.g. [s toFloat]",
        ("Bool", "Int"):    "compare it — e.g. (n != 0)",
        ("Bool", "Float"):  "compare it — e.g. (x != 0.0)",
        ("Bool", "String"): "compare it — e.g. (s == \"true\"); a non-empty String is not true",
        ("String", "Int"):  "convert it — e.g. [n toString]",
        ("String", "Float"): "convert it — e.g. [x toString]",
        ("String", "Bool"): "convert it — e.g. (flag ? \"true\" : \"false\")",
    }

    def _check_scalar_arg(self, want, got, *, where, arg, node) -> None:
        """, shared by user-method sends (_check_param_types) and native
        routes (_boundary_arg): one argument whose declared scalar type `want`
        (Int/Float/Bool/String) disagrees with the inferred `got` is a Yeet error
        at the send, with the one exception of Int -> Float widening. `where` names
        the parameter or route for the message. A `want`/`got` outside the scalar
        set, or either unknown, is left to the other checks."""
        if not want or not got or got == want:
            return
        if want not in self._A3_SCALARS and got not in self._A3_SCALARS:
            return                              # class/protocol/collection: not this check
        if want == "Float" and got == "Int":
            return                              # the one widening Yeet performs
        raise CodeGenError(
            f"{where} expects {want}, but the argument is {got}. "
            f"Yeet does not convert between {got} and {want} implicitly"
            + (" (only Int widens to Float)" if {want, got} <= {"Int", "Float"} else "") + ".",
            getattr(arg, 'line', None) or getattr(node, 'line', None),
            getattr(arg, 'col', None) or getattr(node, 'col', None),
            hint=self._A3_ARG_FIX.get((want, got)))

    def _gen_message_send_original(self, msg: MessageSend) -> str:
        """Translate a Yeet message send to C++.

        This is the largest method in the codegen (~500 lines). It handles every
        [receiver message:arg ...] form and maps it to the right C++ idiom.

        Dispatch order:
          1. super sends       → ParentClass::method(this, args)
          2. Known recv types  → type-specific if-block (Window, Menu, ControlBus…)
          3. User class calls  → recv->method(args) or recv.method(args)
          4. Stdlib types      → Array, String, Map, Set methods
          5. Widget factory    → make_shared<YeetWidget>() + config
          6. Fallthrough       → generic recv->selector(args) best-effort

        ADDING NEW CONSTRUCTS: find the block for the receiver type and add a
        new `if selector_parts == [...]` branch. Use gen_expr() for args.

        Capture safety — easy to get wrong:
          Sync closures (onClick, subscribe):   [&var] reference — safe, runs in-frame
          Async closures (subscribeAsync):      [var] value copy — required, runs off-stack
          Always pass async_capture=True to gen_closure() for async paths.

        Returns: a C++ expression string (no trailing semicolon).
        """
        return _gen_message_send_original(self, msg)


    def _gen_super_message_send(self, msg: MessageSend) -> str:
        """
        Emit a static super-class method call — bypasses C++ vtable.
        [super describe] -> ParentClass::describe()
        [super fetch:"ball"] -> ParentClass::fetch(::std::string("ball"))
        Works by looking up self.current_class -> superclass in self.classes.
        """
        return _gen_super_message_send(self, msg)

    def _self_send_direct(self, receiver, cpp_name):
        """ the `_impl` a self-send inside an `_impl` may call directly, or None."""
        return _self_send_direct(self, receiver, cpp_name)

    def _gen_arg(self, arg) -> str:
        """One message argument; `self` becomes a shared owner (codegen_messages._gen_arg)."""
        return _gen_arg(self, arg)


    def gen_format_with(self, msg: MessageSend, recv: str) -> str:
        """
        Generate code for ["format string" formatWith:[arg1, arg2, ...]].
        The receiver is the format string, the argument is an array literal of values.
        """
        return gen_format_with(self, msg, recv)


    # ------------------------------------------------------------------
    # Stdlib method helpers
    # ------------------------------------------------------------------

    def _is_enum_type(self, yeet_type: str) -> bool:
        """Return True if yeet_type is an enum — the program's or a module's (manifest.enums)."""
        return _is_enum_type(self, yeet_type)

    def _enum_class_form(self, enum_decl) -> bool:
        """A program enum has two C++ shapes: a plain `enum class` (bare cases only), or a
        class with a `Tag`, per-case factories (`Case_case()`) and members — used when any
        case carries values OR the enum declares a method. gen_enum chose by both; every
        USE of an enum chose by associated values alone, so giving an enum a method broke
        `Enum.Case`, `match` and `==` on it everywhere.
        This is the one predicate; gen_enum and every use site ask it."""
        return bool(any(c.associated_values for c in enum_decl.cases) or enum_decl.methods)

    def _is_registry_enum(self, yeet_type: str) -> bool:
        """A module enum from manifest.enums that the program does not shadow."""
        _reg = getattr(self, '_bandolier', None)
        return bool(_reg is not None and _reg.is_enum(yeet_type) and not self._declares(yeet_type))

    def _registry_enum_case(self, type_name: str, case: str, node=None) -> str:
        return _registry_enum_case(self, type_name, case, node)


    def _stdlib_type_to_cpp(self, yeet_type: str) -> str:
        """Convert a Yeet type name to a C++ type for stdlib templating."""
        return _stdlib_type_to_cpp(self, yeet_type)


    def gen_closure(self, closure: ClosureExpr, async_capture: bool = False, escaping: bool = False, lane: str = None,
                    slot: dict = None, bound: dict = None) -> str:
        return gen_closure(self, closure, async_capture, escaping, lane, slot=slot, bound=bound)

    def gen_callback_object(self, closure: ClosureExpr, meta: dict, send_line=None, is_async=None, escaping: bool = False,
                            bound: dict = None) -> str:
        """Closures as objects (Phase 1): a closure in a manifest slot that
        declares a `callback_class` becomes an instance of a generated local
        subclass of it (captures = fields, body = the callback method, `self` =
        the object it belongs to). : an `"owner": "Invocation"` slot, a
        local Invocation subclass. : `bound` — the owner is the send's
        receiver, bound once by the send site; `self` is that binding."""
        return gen_callback_object(self, closure, meta, send_line, is_async=is_async, escaping=escaping, bound=bound)


    def gen_closure_expr(self, expr: Expression) -> str:
        return gen_closure_expr(self, expr)


    def gen_stmt_inline(self, stmt: Statement) -> str:
        return gen_stmt_inline(self, stmt)


    def gen_match_inline(self, stmt) -> str:
        """Generate a match statement as an inline string for use inside closures."""
        return gen_match_inline(self, stmt)


    def gen_if_inline(self, stmt: IfStatement) -> str:
        return gen_if_inline(self, stmt)


    def gen_repeat_inline(self, stmt: RepeatStatement) -> str:
        return gen_repeat_inline(self, stmt)


    # ------------------------------------------------------------------
    # Main entry point
    # ------------------------------------------------------------------

    def gen_main_if_needed(self, program: Program):
        return gen_main_if_needed(self, program)


    def flatten_members(self, decl: ClassDecl) -> List[ASTNode]:
        return flatten_members(self, decl)

