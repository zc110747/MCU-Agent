"""Single entry point for the build/flash/monitor tasks.

Why a Python driver instead of argument juggling in the .bat files
--------------------------------------------------------------
The board has two USB ports and idf.py needs a *different* one per task:
`flash` must use the CH343P (its DTR/RTS drive the auto-reset transistors),
`monitor` must use the native USB port (that is where the console goes).
Resolving that in batch means nested quotes, `for /f` over a command and
delayed expansion -- and a silently empty `%PORT%` then flashes nothing while
still exiting 0.  Here the resolution is three lines of Python and a wrong
answer is a hard error.

Usage:
    python tools/idf_task.py build
    python tools/idf_task.py clean
    python tools/idf_task.py flash [PORT]
    python tools/idf_task.py monitor [PORT]
    python tools/idf_task.py erase [PORT]
    python tools/idf_task.py size
"""
import os
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
LAUNCHER = os.path.join(HERE, "idf_launcher.py")

# idf.py needs a port for these; the default depends on which USB is used.
NEEDS_PORT = ("flash", "monitor", "erase")


def find_port(kind):
    """kind: 'at' (CH343P) or 'console' (native USB)."""
    script = os.path.join(HERE, "find_port.py")
    flag = "--at" if kind == "at" else "--console"
    out = subprocess.run([sys.executable, script, flag],
                         stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                         text=True)
    port = out.stdout.strip()
    if out.returncode != 0 or not port:
        return None
    return port


def run(argv):
    return subprocess.call([sys.executable, LAUNCHER] + argv)


def main(argv):
    if not argv or argv[0] in ("-h", "--help"):
        print(__doc__)
        return 2

    task, rest = argv[0], argv[1:]
    port = None

    if task in NEEDS_PORT:
        if rest and not rest[0].startswith("-"):
            port = rest.pop(0)
        if not port:
            # monitor wants the console port; flashing goes through the bridge.
            port = find_port("console" if task == "monitor" else "at")
        if not port:
            sys.stderr.write(
                "ERROR: no %s port found. Plug the board in and re-run, or pass "
                "the COM port explicitly: %s %s COMx\n"
                % ("console (USB2)" if task == "monitor" else "CH343P (USB1)",
                   "flash.bat" if task == "flash" else "monitor.bat", task))
            return 1
        print("==> port %s" % port)
        rest = ["-p", port] + rest

    if task == "clean":
        rc = run(["fullclean"])
        if rc != 0:
            return rc
        return run(["build"])

    if task == "size":
        return run(["size"])

    if task in NEEDS_PORT:
        # A flash that follows an edit must not link against stale objects.
        return run([task] + rest)

    return run([task] + rest)


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
