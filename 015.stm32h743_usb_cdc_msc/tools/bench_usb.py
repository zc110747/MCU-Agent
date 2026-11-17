#!/usr/bin/env python3
"""Throughput benchmark for the 015 SD virtual disk.

Three things are measured, all against the real device (no cache tricks):

  1. sequential write   - plain WriteFile + FlushFileBuffers, so the number
                          includes the USB round trip *and* the card's program
                          time
  2. sequential read    - CreateFileW with FILE_FLAG_NO_BUFFERING, so the OS
                          cache cannot answer for the device
  3. 4 KiB random write - the FAT32 cluster is 16 KiB, so a 4 KiB rewrite hits
                          the read-modify-write path (the interesting worst case)

Everything read back is checked byte for byte; a throughput number from a
device that returns wrong bytes is worth nothing.

Usage:
    python tools/bench_usb.py --drive E:
    python tools/bench_usb.py --drive E: --mb 32 --rounds 3
    python tools/bench_usb.py --drive E: --port COM27 --com-load
"""

import argparse
import hashlib
import os
import random
import sys
import threading
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from verify_usb import raw_read                      # noqa: E402


def human(kb_s):
    if kb_s >= 1024:
        return "%.2f MB/s" % (kb_s / 1024.0)
    return "%.0f KB/s" % kb_s


# ---------------------------------------------------------------------------
def fresh(path):
    """Start each round from a non-existent file.

    Re-opening an existing file with O_TRUNC fails with ERROR_ACCESS_DENIED on
    this machine for *every* removable FAT volume (reproduced on a second,
    unrelated MSC device), so deleting first keeps the benchmark honest and
    makes each round allocate its clusters from scratch.
    """
    try:
        os.remove(path)
    except FileNotFoundError:
        pass


def seq_write(path, size_mb, chunk=1024 * 1024):
    fresh(path)
    block = bytes((i * 19 + 5) & 0xFF for i in range(chunk))
    t0 = time.perf_counter()
    written = 0
    with open(path, "wb", buffering=0) as f:
        for _ in range(size_mb):
            written += f.write(block)
        os.fsync(f.fileno())
    dt = time.perf_counter() - t0
    return written, dt


def seq_read(path, size_mb):
    t0 = time.perf_counter()
    n, digest = raw_read(path)
    dt = time.perf_counter() - t0
    return n, dt, digest


def rand_write_4k(path, size_mb, count):
    """Rewrite 4 KiB blocks at random offsets inside a size_mb region."""
    span = size_mb * 1024 * 1024
    blocks = span // 4096
    rnd = random.Random(0x5EED)
    payload = bytes((i * 41 + 7) & 0xFF for i in range(4096))

    with open(path, "r+b", buffering=0) as f:
        t0 = time.perf_counter()
        for _ in range(count):
            f.seek(rnd.randrange(blocks) * 4096)
            f.write(payload)
        os.fsync(f.fileno())
        dt = time.perf_counter() - t0
    return count * 4096, dt


class ComLoad(threading.Thread):
    """Keep the virtual COM port busy so USB bandwidth is contended."""

    def __init__(self, port, chunk=1024):
        super().__init__(daemon=True)
        self.port = port
        self.chunk = chunk
        self.stop_flag = threading.Event()
        self.bytes = 0
        self.error = None
        self._sp = None

    def run(self):
        import serial
        try:
            self._sp = serial.Serial(self.port, 115200, timeout=1.0, write_timeout=1.0)
            self._sp.reset_input_buffer()
            payload = bytes((i * 3 + 1) & 0xFF for i in range(self.chunk))
            while not self.stop_flag.is_set():
                self._sp.write(payload)
                got = self._sp.read(self.chunk)
                self.bytes += self.chunk + len(got)
        except Exception as exc:                     # noqa: BLE001
            self.error = str(exc)

    def stop(self):
        self.stop_flag.set()
        self.join(timeout=3.0)
        if self._sp is not None:
            try:
                self._sp.close()
            except Exception:                        # noqa: BLE001
                pass


# ---------------------------------------------------------------------------
def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--drive", required=True, help="volume letter, e.g. E:")
    ap.add_argument("--mb", type=int, default=16, help="sequential test size in MiB")
    ap.add_argument("--rounds", type=int, default=2, help="sequential rounds")
    ap.add_argument("--rand-count", type=int, default=200, help="4 KiB random writes")
    ap.add_argument("--port", default=None)
    ap.add_argument("--com-load", action="store_true",
                    help="measure write throughput with the virtual COM saturated")
    args = ap.parse_args()

    drive = args.drive.rstrip("\\/")
    if len(drive) == 1:
        drive += ":"
    base = drive + os.sep
    path = os.path.join(base, "_bench.bin")

    if not os.path.isdir(base):
        print("drive %s not accessible" % drive)
        return 2

    rows = []

    # ---- 1. sequential write / read -------------------------------------
    for r in range(args.rounds):
        n, dt = seq_write(path, args.mb)
        rows.append(("seq write  %2d MiB" % args.mb, n, dt, "round %d" % (r + 1)))

        n, dt, digest = seq_read(path, args.mb)
        rows.append(("seq read   %2d MiB" % args.mb, n, dt, "sha %s" % digest[:8]))

    # content check: what we wrote on the last round must read back
    want = hashlib.sha256(b"".join(
        bytes((i * 19 + 5) & 0xFF for i in range(1024 * 1024)) for _ in range(args.mb))).hexdigest()
    n, dt, digest = seq_read(path, args.mb)
    rows.append(("read verify %2d MiB" % args.mb, n, dt,
                 "MATCH" if digest == want else "MISMATCH"))

    # ---- 2. 4 KiB random rewrite ----------------------------------------
    # fill the region once so every rewrite is a real read-modify-write
    seq_write(path, max(4, args.mb // 4))
    n, dt = rand_write_4k(path, max(4, args.mb // 4), args.rand_count)
    rows.append(("4 KiB random x%d" % args.rand_count, n, dt, "cluster 16 KiB"))

    # ---- 3. with the virtual COM saturated ------------------------------
    if args.com_load and args.port:
        load = ComLoad(args.port)
        load.start()
        time.sleep(0.5)
        n, dt = seq_write(path, max(4, args.mb // 2))
        rows.append(("seq write  %2d MiB +COM" % max(4, args.mb // 2), n, dt, "COM busy"))
        load.stop()
        if load.error:
            rows.append(("COM load", 0, 0, "FAILED: %s" % load.error))

    os.remove(path)

    # ---- report ---------------------------------------------------------
    print()
    print("  %-24s %10s %9s   %s" % ("case", "bytes", "time", "throughput"))
    print("  " + "-" * 68)
    for name, n, dt, note in rows:
        if dt <= 0:
            print("  %-24s %10s %9s   %s" % (name, "-", "-", note))
            continue
        kb_s = (n / 1024.0) / dt
        print("  %-24s %10d %8.2fs   %-10s  %s" % (name, n, dt, human(kb_s), note))
    print()
    return 0


if __name__ == "__main__":
    sys.exit(main())
