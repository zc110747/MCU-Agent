"""Run idf.py inside the ESP-IDF venv without a shell wrapper on PATH.

Why this exists
---------------
`idf.py` is a script that has to be executed by the *IDF* Python interpreter,
and on Windows the interpreter also has to be reachable as an absolute path --
the host shell may otherwise resolve `python` to a different installation and
the CMake/Ninja chain then fails with a mismatched-module error that looks like
a project problem.

MSYSTEM is removed because Git Bash exports it and idf.py's Windows detection
keys off it; with MSYSTEM set, idf.py tries the POSIX branch and cannot find
the toolchain.

Usage:
    python tools/idf_launcher.py build
    python tools/idf_launcher.py -p COM21 flash monitor
"""
import os
import runpy
import sys

os.environ.pop("MSYSTEM", None)

idf_path = os.environ.get("IDF_PATH")
if not idf_path:
    sys.exit("IDF_PATH is not set - call tools/idf_env.bat (or tools/env.sh) first")

idf_py = os.path.join(idf_path, "tools", "idf.py")
if not os.path.isfile(idf_py):
    sys.exit("idf.py not found under IDF_PATH=%s" % idf_path)

sys.path.insert(0, os.path.join(idf_path, "tools"))
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
sys.argv = ["idf.py"] + sys.argv[1:]

runpy.run_path(idf_py, run_name="__main__")
