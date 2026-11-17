#!/usr/bin/env python3
"""End-to-end check of the 015 SD virtual disk + virtual COM port.

Covers, in this order:
  A. block integrity   - 1 MiB write, fsync, read back, SHA-256 compare
  B. small file set    - 20 x 4 KiB files, content verify, delete
  C. directory ops     - mkdir / rename / rmdir
  D. virtual COM echo  - 1 / 64 / 512 / 1024 / 2048 byte frames, byte exact

Usage:
    python tools/verify_usb.py --drive E: --port COM27
    python tools/verify_usb.py --drive E:            # skip the serial part

Exit code 0 = every check passed.
"""

import argparse
import hashlib
import os
import shutil
import sys
import time

PASS = 0
FAIL = 0
RESULTS = []


def check(name, ok, detail=""):
    global PASS, FAIL
    if ok:
        PASS += 1
        RESULTS.append(("PASS", name, detail))
    else:
        FAIL += 1
        RESULTS.append(("FAIL", name, detail))


# ---------------------------------------------------------------------------
# A. block integrity
# ---------------------------------------------------------------------------
def raw_read(path, chunk=64 * 1024):
    """Read a file with FILE_FLAG_NO_BUFFERING so the number is the device's.

    Returns (bytes_read, digest) - the buffer is page aligned because
    unbuffered I/O requires the transfer size and address to be sector
    aligned, and VirtualAlloc gives us that for free.
    """
    import ctypes
    from ctypes import wintypes

    k32 = ctypes.WinDLL("kernel32", use_last_error=True)
    k32.CreateFileW.restype = wintypes.HANDLE
    k32.CreateFileW.argtypes = [wintypes.LPCWSTR, wintypes.DWORD, wintypes.DWORD,
                               wintypes.LPVOID, wintypes.DWORD, wintypes.DWORD,
                               wintypes.HANDLE]
    k32.ReadFile.argtypes = [wintypes.HANDLE, wintypes.LPVOID, wintypes.DWORD,
                             ctypes.POINTER(wintypes.DWORD), wintypes.LPVOID]
    k32.VirtualAlloc.restype = wintypes.LPVOID
    k32.VirtualAlloc.argtypes = [wintypes.LPVOID, ctypes.c_size_t,
                                 wintypes.DWORD, wintypes.DWORD]
    k32.VirtualFree.argtypes = [wintypes.LPVOID, ctypes.c_size_t, wintypes.DWORD]
    k32.CloseHandle.argtypes = [wintypes.HANDLE]

    GENERIC_READ = 0x80000000
    OPEN_EXISTING = 3
    FILE_FLAG_NO_BUFFERING = 0x20000000
    FILE_FLAG_SEQUENTIAL_SCAN = 0x08000000
    MEM_COMMIT_RESERVE = 0x1000 | 0x2000
    MEM_RELEASE = 0x8000

    h = k32.CreateFileW(path, GENERIC_READ, 0, None, OPEN_EXISTING,
                        FILE_FLAG_NO_BUFFERING | FILE_FLAG_SEQUENTIAL_SCAN, None)
    if h in (None, wintypes.HANDLE(-1).value):
        return 0, ""

    buf = k32.VirtualAlloc(None, chunk, MEM_COMMIT_RESERVE, 0x04)  # PAGE_READWRITE
    digest = hashlib.sha256()
    total = 0
    got = wintypes.DWORD(0)

    while True:
        if not k32.ReadFile(h, buf, chunk, ctypes.byref(got), None):
            break
        if got.value == 0:
            break
        digest.update(ctypes.string_at(buf, got.value))
        total += got.value

    k32.VirtualFree(buf, 0, MEM_RELEASE)
    k32.CloseHandle(h)
    return total, digest.hexdigest()


def test_block(size_mb, drive):
    path = os.path.join(drive + os.sep, "_verify_1m.bin")
    payload = bytes((i * 37 + 11) & 0xFF for i in range(1024 * 1024))
    payload = (payload * size_mb)[: size_mb * 1024 * 1024]
    want = hashlib.sha256(payload).hexdigest()

    t0 = time.time()
    with open(path, "wb", buffering=0) as f:
        f.write(payload)
        os.fsync(f.fileno())
    dt_write = time.time() - t0

    # Cached read first (proves the bytes are what we wrote), then an
    # unbuffered pass to measure what the device itself delivers.
    with open(path, "rb", buffering=0) as f:
        cached = f.read()

    t0 = time.time()
    nraw, raw_digest = raw_read(path)
    dt_raw = time.time() - t0

    check("A1 %d MiB write/readback SHA-256" % size_mb,
          hashlib.sha256(cached).hexdigest() == want, want[:16])
    if dt_write > 0:
        check("A2 write throughput (fsync)", True, "%.0f KB/s" % (size_mb * 1024 / dt_write))
    check("A3 unbuffered read", raw_digest == want,
          "%.0f KB/s, %d B" % ((nraw / 1024) / dt_raw if dt_raw > 0 else 0, nraw))
    os.remove(path)


# ---------------------------------------------------------------------------
# B. many small files
# ---------------------------------------------------------------------------
def test_small_files(drive, count=20, kb=4):
    ok = 0
    root = os.path.join(drive + os.sep, "_verify_dir")
    if os.path.isdir(root):
        shutil.rmtree(root, ignore_errors=True)
    os.makedirs(root, exist_ok=True)

    for i in range(count):
        p = os.path.join(root, "f%02d.bin" % i)
        data = bytes(((i * 17 + j) & 0xFF) for j in range(kb * 1024))
        with open(p, "wb") as f:
            f.write(data)
            os.fsync(f.fileno())
        with open(p, "rb") as f:
            if f.read() == data:
                ok += 1
    check("B1 %d x %d KiB files verified" % (count, kb), ok == count, "%d/%d" % (ok, count))

    # rename + delete
    src = os.path.join(root, "f00.bin")
    dst = os.path.join(root, "renamed.bin")
    os.rename(src, dst)
    check("B2 rename", os.path.exists(dst) and not os.path.exists(src))

    removed = 0
    for n in os.listdir(root):
        os.remove(os.path.join(root, n))
        removed += 1
    check("B3 delete %d files" % removed, removed == count)
    os.rmdir(root)
    check("B4 rmdir", not os.path.exists(root))


# ---------------------------------------------------------------------------
# C. directory tree
# ---------------------------------------------------------------------------
def test_dirs(drive):
    root = os.path.join(drive + os.sep, "_verify_tree")
    sub = os.path.join(root, "a", "b")
    if os.path.isdir(root):
        shutil.rmtree(root, ignore_errors=True)
    os.makedirs(sub)
    p = os.path.join(sub, "deep.txt")
    with open(p, "w") as f:
        f.write("hello")
    check("C1 nested mkdir + file", os.path.isfile(p))
    shutil.rmtree(root, ignore_errors=True)
    check("C2 recursive delete", not os.path.exists(root))


# ---------------------------------------------------------------------------
# D. virtual COM echo
# ---------------------------------------------------------------------------
def test_serial(port, sizes):
    import serial

    try:
        sp = serial.Serial(port, 115200, timeout=2.0, write_timeout=2.0)
    except Exception as exc:                      # noqa: BLE001
        check("D0 open %s" % port, False, str(exc))
        return

    # drain whatever the driver still holds from an earlier session
    sp.reset_input_buffer()
    time.sleep(0.3)
    sp.reset_input_buffer()

    for n in sizes:
        payload = bytes((i * 7 + 3) & 0xFF for i in range(n))
        sp.write(payload)
        sp.flush()
        got = b""
        deadline = time.time() + 3.0
        while len(got) < n and time.time() < deadline:
            got += sp.read(n - len(got))
        check("D1 echo %d B" % n, got == payload, "%d/%d" % (len(got), n))

    sp.close()


# ---------------------------------------------------------------------------
def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--drive", required=True, help="volume letter, e.g. E:")
    ap.add_argument("--port", default=None, help="virtual COM port, e.g. COM27")
    ap.add_argument("--mb", type=int, default=4, help="size of the block test in MiB")
    args = ap.parse_args()

    drive = args.drive.rstrip("\\/")
    if len(drive) == 1:
        drive += ":"

    if not os.path.isdir(drive + os.sep):
        print("drive %s not accessible" % drive)
        return 2

    t0 = time.time()
    test_block(args.mb, drive)
    test_small_files(drive)
    test_dirs(drive)
    if args.port:
        test_serial(args.port, [1, 64, 512, 1024, 2048])

    elapsed = time.time() - t0
    width = max(len(r[1]) for r in RESULTS)
    print()
    for state, name, detail in RESULTS:
        print("  [%s] %-*s  %s" % (state, width, name, detail))
    print("\n  %d passed, %d failed  (%.1f s)" % (PASS, FAIL, elapsed))
    return 0 if FAIL == 0 else 1


if __name__ == "__main__":
    sys.exit(main())
