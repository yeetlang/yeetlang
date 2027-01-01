#!/usr/bin/env python3
"""
test_closure_lane.py — B.1: closure slots carry a `lane` (main|background|loop),
and `async` is a derived back-compat alias (async == lane == "background").

The marks live in the module headers (YEET_LANE_CLOSURE(n, lane)); gen_manifest
emits `lane` + `async` into closure_args. This checks the two relabelled families:
  * OS      after:do:    -> lane "main"  (A.4 made it a main-lane timerfd)
  * Sockets on<Event>:   -> lane "loop"  (they fire from the EventLoop thread)
Both were `async: true` before B.1; the UI-thread guard keyed on that, which is why a
UI call inside a Socket handler was a false error. They are now non-background, so
`async` is false while the slot stays a deferred handler (captures still copy).
"""

import glob
import json
import os
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
MODULES = os.path.join(HERE, "..", "..", "modules")


def _manifest(mod):
    hits = glob.glob(os.path.join(MODULES, mod, "extern", "manifests", "*.manifest.json"))
    return json.load(open(hits[0])) if hits else None


def _slot(man, selector, idx="0"):
    for r in (man or {}).get("routing", []):
        for s in r.get("selectors", []):
            if s.get("selector") == selector:
                return (s.get("closure_args") or {}).get(idx)
    return None


def main():
    sys.path.insert(0, HERE)
    from _report import Reporter
    R = Reporter("Closure lane      (B.1: lane: replaces async)")

    os_man = _manifest("Yeet.Foundation.OS")
    sk_man = _manifest("Yeet.Net.Sockets")
    cb_man = _manifest("Yeet.Foundation.ControlBus")
    after = _slot(os_man, "after:do:", "1")
    onread = _slot(sk_man, "onReadable:", "0")
    sub_async = _slot(cb_man, "subscribeAsync:", "0")
    sub_sync = _slot(cb_man, "subscribe:closureHandler:", "1")

    if after is None or onread is None or sub_async is None or sub_sync is None:
        R.fail("locate after:do: / onReadable: / subscribe* closure slots")
        return R.finish()

    checks = [
        # OS: after:do: is a main-lane timerfd (A.4).
        ("after:do: is lane 'main'",             after.get("lane") == "main"),
        ("after:do: async alias is false",       after.get("async") is False),
        # Sockets: handlers fire from the EventLoop thread (the main lane), not a pool.
        ("Socket onReadable: is lane 'loop'",    onread.get("lane") == "loop"),
        ("Socket onReadable: async alias false", onread.get("async") is False),
        ("Socket onReadable: keeps its param_type (Bytes)", onread.get("param_type") == "Bytes"),
        # ControlBus: the canonical background/main example.
        ("ControlBus subscribeAsync: is lane 'background'", sub_async.get("lane") == "background"),
        ("ControlBus subscribeAsync: async alias true",     sub_async.get("async") is True),
        ("ControlBus subscribe: is lane 'main'",            sub_sync.get("lane") == "main"),
        ("ControlBus subscribe: async alias false",         sub_sync.get("async") is False),
    ]
    # The derivation holds across every lane-marked slot in all three modules.
    derived_ok = True
    for man in (os_man, sk_man, cb_man):
        for r in man.get("routing", []):
            for s in r.get("selectors", []):
                for ca in (s.get("closure_args") or {}).values():
                    if "lane" in ca and ca.get("async") != (ca["lane"] == "background"):
                        derived_ok = False
    checks.append(("async == (lane == 'background') for every marked slot", derived_ok))

    # Schema guards the lane vocabulary: a bogus lane is rejected, the three real
    # lanes are accepted. (T1 validates every manifest against this schema.)
    # Load the schema FIRST so the no-jsonschema fallback below can still read its
    # lane enum — importing jsonschema must not gate whether `schema` exists.
    schema = json.load(open(os.path.join(HERE, "..", "..", "schemas", "manifest.schema.json")))
    try:
        import jsonschema
        slot_schema = _find_slot_schema(schema)
        if slot_schema is None:
            checks.append(("found the closure-slot subschema with a lane enum", False))
        else:
            def _accepts(lane):
                # every closure slot now also declares its owner (closures as objects,
                # ): callback_class | owner | owner_pending — exactly one
                try:
                    jsonschema.validate({"lane": lane, "owner": "Invocation"}, slot_schema); return True
                except jsonschema.ValidationError:
                    return False
            checks.append(("schema accepts lane 'main'/'background'/'loop'",
                           all(_accepts(l) for l in ("main", "background", "loop"))))
            checks.append(("schema REJECTS an invalid lane ('bogus')", not _accepts("bogus")))
    except ImportError:
        checks.append(("schema lane enum is exactly {main,background,loop}",
                       _lane_enum(schema) == ["main", "background", "loop"]))

    for label, ok in checks:
        R.record(label, ok)
    return R.finish()


def _find_slot_schema(node):
    """The per-closure-slot object schema — the one whose properties include a
    `lane` with an enum. Walked generically so a schema reshape doesn't break this."""
    if isinstance(node, dict):
        props = node.get("properties")
        if isinstance(props, dict) and "lane" in props and "enum" in (props["lane"] or {}):
            return node
        for v in node.values():
            found = _find_slot_schema(v)
            if found is not None:
                return found
    elif isinstance(node, list):
        for v in node:
            found = _find_slot_schema(v)
            if found is not None:
                return found
    return None


def _lane_enum(schema):
    s = _find_slot_schema(schema)
    return (s or {}).get("properties", {}).get("lane", {}).get("enum")


if __name__ == "__main__":
    sys.exit(main())
