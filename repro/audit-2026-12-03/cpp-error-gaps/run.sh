#!/usr/bin/env bash
# pass43 (2026-12-08): how often does a wrong program reach the C++ compiler?
# Makes 240 small wrong edits to base.yeet (a typo in a selector, a property, a class
# method; a dropped or extra argument; a changed type; a line moved or doubled) and, for
# each, runs `yeet check` and then `yeet build`:
#   caught  the Yeet front end refused it
#   valid   the edit happens to be another correct program
#   LEAK    the check passed and the C++ compiler refused it  <- must not happen (design §1.6)
# Before pass43: LEAK 44.  After pass43: 5.  After pass45: 0 (results-*.txt). Takes about 8 minutes.
# YEETC=<path to yeetc.py> surveys another tree.
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
cd "$HERE" && YEET_NO_SDK=1 python3 mutate.py base.yeet "${1:-240}" "${2:-2}" --jobs "${JOBS:-2}" --out /tmp/yeet_mutants.jsonl
