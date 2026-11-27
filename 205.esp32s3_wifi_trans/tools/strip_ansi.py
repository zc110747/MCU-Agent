"""Strip ANSI escape sequences from a log file, in place.

idf.py colourises its output and the escape bytes make a captured log
unreadable in any tool that does not emulate a terminal -- which includes the
diff/read tools used to review a build result.
"""
import re
import sys
from pathlib import Path

ANSI = re.compile(rb"\x1b\[[0-9;?]*[a-zA-Z]|\x1b\][^\x07]*\x07|\x1b[=>]")

for name in sys.argv[1:]:
    p = Path(name)
    if not p.is_file():
        continue
    raw = p.read_bytes()
    p.write_bytes(ANSI.sub(b"", raw))
