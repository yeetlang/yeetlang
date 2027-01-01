#!/usr/bin/env python3
import sys, os, subprocess
real = os.path.join(os.path.dirname(os.path.abspath(__file__)), "transpiler", "yeetc.py")
sys.exit(subprocess.call([sys.executable, real] + sys.argv[1:]))
