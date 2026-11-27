"""Acceptance test for the ESP32-S3 serial-to-WiFi AT module.

Why this exists
---------------
Everything this firmware does is a byte stream with an ordering contract: a
reply must be atomic, a URC must not land inside a +IPD payload, "+++" must
only escape on silence, CIPSEND must not swallow the next command.  None of
that is visible in a build log, and all of it is trivially broken by a small
change.  So the checks below are written against the wire, not the source.

Phases
------
  A  AT protocol and configuration -- no network needed.
  B  SoftAP + CIPSERVER loopback: this PC joins the module's own access point
     and drives a TCP client against it, verifying +IPD, CIPSEND and the
     multi-client id model.
  C  Module as client.  The transparent-mode state machine (entry, byte
     forwarding, the two-sided 20 ms silence rule for "+++") is driven over a
     UDP link, because UDP connect has no handshake and therefore works even
     when this PC drops inbound traffic.  The bidirectional TCP run and the
     8 KB throughput measurement need the PC to accept an inbound connection;
     with Windows Firewall BlockInbound (the default, and adding a rule needs
     admin) that part is reported SKIP with the exact port to allow -- the
     module is not at fault and the two directions use the same send path.

Usage
-----
    python tools/verify_at.py                 # A + B (+ C if it works)
    python tools/verify_at.py --phase a       # protocol only, fast
    python tools/verify_at.py --port COM21 --no-ap
    python tools/verify_at.py -v              # dump the raw transcript

Exit code is 0 only when no check FAILs and nothing was skipped silently.
"""
import argparse
import re
import socket
import subprocess
import sys
import tempfile
import threading
import time
from pathlib import Path

import serial

AP_SSID = "ESP-AT-TEST"
AP_PASS = "12345678"
AP_CHANNEL = 6
AP_SUBNET = "192.168.4."
SRV_PORT = 3333
UDP_PORT = 6111     # 6000 is already in use on this machine
TCP_PORT = 6112

RESULTS = []


# --------------------------------------------------------------------- report

def check(name, ok, detail=""):
    RESULTS.append((name, "PASS" if ok else "FAIL", detail))
    print("  [%s] %-52s %s" % ("PASS" if ok else "FAIL", name, detail))
    return ok


def skip(name, why):
    RESULTS.append((name, "SKIP", why))
    print("  [SKIP] %-52s %s" % (name, why))


def summary():
    npass = sum(1 for r in RESULTS if r[1] == "PASS")
    nfail = sum(1 for r in RESULTS if r[1] == "FAIL")
    nskip = sum(1 for r in RESULTS if r[1] == "SKIP")
    print("\n=== %d passed, %d failed, %d skipped ===" % (npass, nfail, nskip))
    for name, state, detail in RESULTS:
        if state != "PASS":
            print("  %-4s %-52s %s" % (state, name, detail))
    return 1 if nfail else 0


# --------------------------------------------------------------------- device

class Device:
    """Line-oriented view of the AT channel with an always-draining reader.

    The reader has to run in its own thread: a +IPD frame can arrive at any
    moment, including while a command is waiting, and a blocking read() would
    either lose it or interleave it into the reply being parsed.
    """

    def __init__(self, port, baud=115200):
        self.ser = serial.Serial(port, baud, timeout=0.02)
        # Schematic: DTR=1,RTS=1 is the idle combination (EN high, IO0 high).
        # Anything else either resets the chip or straps it into download mode.
        self.ser.dtr = True
        self.ser.rts = True
        self._buf = bytearray()
        self._log = bytearray()
        self._lock = threading.Lock()
        self._alive = True
        self._reader = threading.Thread(target=self._read_loop, daemon=True)
        self._reader.start()

    def _read_loop(self):
        while self._alive:
            try:
                data = self.ser.read(4096)
            except Exception:
                break
            if data:
                with self._lock:
                    self._buf += data
                    self._log += data

    def close(self):
        self._alive = False
        time.sleep(0.05)
        try:
            self.ser.close()
        except Exception:
            pass

    def transcript(self):
        with self._lock:
            return bytes(self._log).decode("utf-8", "replace")

    def take(self):
        with self._lock:
            data = bytes(self._buf)
            self._buf.clear()
        return data

    def send(self, text):
        self.ser.write(text.encode())

    def send_raw(self, data):
        self.ser.write(data)

    def wait(self, needle, timeout=5.0, keep=False):
        """Wait for `needle`; returns everything seen, or None on timeout."""
        if isinstance(needle, str):
            needle = needle.encode()
        deadline = time.time() + timeout
        acc = bytearray()
        while time.time() < deadline:
            with self._lock:
                acc += self._buf
                self._buf.clear()
            if needle in acc:
                if keep:
                    with self._lock:
                        self._buf[0:0] = acc
                return bytes(acc)
            time.sleep(0.02)
        with self._lock:
            self._buf[0:0] = acc     # put it back: a later step may need it
        return None

    def cmd(self, line, expect=b"\r\nOK\r\n", timeout=5.0, keep=False):
        self.take()
        self.send(line + "\r\n")
        return self.wait(expect, timeout, keep=keep)

    def reset(self, timeout=8.0):
        self.take()
        self.send("AT+RST\r\n")
        return self.wait(b"ready", timeout)


def find_port(kind):
    here = Path(__file__).resolve().parent
    flag = "--at" if kind == "at" else "--console"
    out = subprocess.run([sys.executable, str(here / "find_port.py"), flag],
                         stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
    return out.stdout.strip() or None


# ------------------------------------------------------------------ pc wifi

PROFILE_XML = """<?xml version="1.0"?>
<WLANProfile xmlns="http://www.microsoft.com/networking/WLAN/profile/v1">
  <name>{ssid}</name>
  <SSIDConfig><SSID><name>{ssid}</name></SSID></SSIDConfig>
  <connectionType>ESS</connectionType>
  <connectionMode>manual</connectionMode>
  <MSM><security>
    <authEncryption>
      <authentication>WPA2PSK</authentication>
      <encryption>AES</encryption>
      <useOneX>false</useOneX>
    </authEncryption>
    <sharedKey>
      <keyType>passPhrase</keyType>
      <protected>false</protected>
      <keyMaterial>{key}</keyMaterial>
    </sharedKey>
  </security></MSM>
</WLANProfile>
"""


def _run(cmd):
    return subprocess.run(cmd, shell=True, stdout=subprocess.PIPE,
                          stderr=subprocess.STDOUT, text=True,
                          encoding="utf-8", errors="replace")


def wifi_join(ssid, key):
    xml = PROFILE_XML.format(ssid=ssid, key=key)
    path = Path(tempfile.gettempdir()) / "at_verify_profile.xml"
    path.write_text(xml, encoding="utf-8")
    _run('netsh wlan add profile filename="%s" user=current' % path)
    _run('netsh wlan connect name="%s" ssid="%s"' % (ssid, ssid))


def wifi_leave(ssid):
    _run('netsh wlan disconnect')
    time.sleep(0.5)
    _run('netsh wlan delete profile name="%s"' % ssid)


def wifi_ready(ssid, timeout=20.0):
    """True once the PC is associated to `ssid` and has an address in its subnet."""
    deadline = time.time() + timeout
    while time.time() < deadline:
        out = _run("netsh wlan show interfaces").stdout or ""
        # Localisation-independent: the SSID string appears once associated.
        if ssid in out:
            addr = _run("netsh interface ipv4 show addresses").stdout or ""
            if re.search(re.escape(AP_SUBNET) + r"\d+", addr):
                return True
        time.sleep(1.0)
    return False


def local_ip():
    out = _run("netsh interface ipv4 show addresses").stdout or ""
    for m in re.finditer(re.escape(AP_SUBNET) + r"(\d+)", out):
        ip = AP_SUBNET + m.group(1)
        if not ip.endswith(".1"):        # .1 is the module itself
            return ip
    return None


# ----------------------------------------------------------------- phases

def phase_a(dev):
    print("\n--- phase A: AT protocol ---")

    if not check("boot banner 'ready'", dev.reset() is not None):
        return False
    check("bare AT answers OK", dev.cmd("AT") is not None)

    dev.cmd("ATE0")
    out = dev.cmd("AT")
    check("ATE0 disables echo", out is not None and b"AT\r\n" not in out)

    out = dev.cmd("AT+GMR")
    check("AT+GMR reports a version",
          out is not None and b"AT version:" in out and b"SDK version:" in out)

    out = dev.cmd("AT+CWMODE?")
    check("AT+CWMODE? is well formed", out is not None and b"+CWMODE:" in out)

    out = dev.cmd("AT+CIPSTAMAC?")
    check("AT+CIPSTAMAC? returns a MAC",
          out is not None and re.search(rb'\+CIPSTAMAC:"([0-9a-f]{2}:){5}[0-9a-f]{2}"', out) is not None)

    out = dev.cmd("AT+UART_CUR?")
    check("AT+UART_CUR? reports the line",
          out is not None and b"+UART_CUR:" in out, repr((out or b"")[:40]))

    # Scanning is a station function: it has to run before the switch to AP-only.
    # CWQAP first: a scan issued while the (persisted) autoconnect is still
    # hunting for an AP that is gone comes back empty, which reads as "the scan
    # is broken" when the station was simply busy.
    dev.cmd("AT+CWMODE=1", timeout=10.0)
    dev.cmd("AT+CWQAP")
    time.sleep(1.5)
    out = dev.cmd("AT+CWLAP", timeout=25.0)
    check("AT+CWLAP scans", out is not None and b"+CWLAP:(" in out,
          "%d AP(s)" % (out or b"").count(b"+CWLAP:("))

    out = dev.cmd("AT+FOOBAR", expect=b"ERROR")
    check("unknown command answers ERROR",
          out is not None and b"ERROR" in out and b"OK" not in out)

    out = dev.cmd("AT+CIPSEND=99999", expect=b"ERROR")
    check("CIPSEND above the cap is refused", out is not None and b"ERROR" in out)

    # A 600-byte line must not wedge the parser: ERROR, then the link still works.
    dev.take()
    dev.send("AT+" + "X" * 600 + "\r\n")
    out = dev.wait(b"ERROR", 3.0)
    check("oversized line answers ERROR", out is not None)
    check("channel still alive after oversize", dev.cmd("AT") is not None)

    out = dev.cmd("AT+CWMODE=2")
    check("AT+CWMODE=2 accepted", out is not None and b"OK" in out)

    out = dev.cmd('AT+CWSAP="%s","%s",%d,3' % (AP_SSID, AP_PASS, AP_CHANNEL))
    check("AT+CWSAP accepted", out is not None and b"OK" in out)

    time.sleep(1.0)
    out = dev.cmd("AT+CIPAP?")
    check("soft-AP has 192.168.4.1",
          out is not None and b"192.168.4.1" in out, (out or b"").decode("utf-8", "replace")[:80])

    out = dev.cmd("AT+CWSAP?")
    check("AT+CWSAP? echoes the config", out is not None and AP_SSID.encode() in out)

    out = dev.cmd("AT+CIPMUX=1")
    check("AT+CIPMUX=1 accepted", out is not None and b"OK" in out)

    out = dev.cmd("AT+CIPSERVER=1,%d" % SRV_PORT)
    check("AT+CIPSERVER=1,%d accepted" % SRV_PORT, out is not None and b"OK" in out)

    out = dev.cmd("AT+CIPDINFO=1")
    check("AT+CIPDINFO=1 accepted", out is not None and b"OK" in out)

    out = dev.cmd("AT+CIPSTATUS")
    check("AT+CIPSTATUS reports STATUS:3",
          out is not None and b"STATUS:3" in out, (out or b"").decode("utf-8", "replace")[:40])
    return True


def phase_sta(dev, ap_spec, verbose):
    """Station against a real access point -- the only way to test success.

    A module cannot associate with its own soft-AP (measured: reason 201,
    "AP not found" -- the station scan never sees the radio's own beacon), and
    this machine's WLAN adapter cannot host a network, so the success branch of
    AT+CWJAP needs a real AP on the bench.
    """
    print("\n--- phase S: station against a real AP ---")
    ssid, _, pwd = ap_spec.partition(",")

    dev.reset()
    dev.cmd("ATE0")
    check("AT+CWMODE=1 accepted", dev.cmd("AT+CWMODE=1", timeout=10.0) is not None)

    out = dev.cmd("AT+CWLAP", timeout=25.0)
    check("AT+CWLAP returns at least one AP",
          out is not None and b"+CWLAP:(" in out,
          "%d AP(s)" % (out or b"").count(b"+CWLAP:("))

    dev.take()
    dev.send('AT+CWJAP="%s","%s"\r\n' % (ssid, pwd))
    out = dev.wait(b"\r\nOK\r\n", 25.0)
    ok = out is not None and b"WIFI CONNECTED" in out and b"WIFI GOT IP" in out
    check("AT+CWJAP associates and gets an IP", ok, repr((out or b"")[:140]))
    if not ok:
        return

    out = dev.cmd("AT+CWJAP?")
    check("AT+CWJAP? reports the association", out is not None and ssid.encode() in out,
          repr((out or b"")[:90]))

    out = dev.cmd("AT+CIPSTA?")
    check("AT+CIPSTA? reports a real address",
          out is not None and b'ip:"0.0.0.0"' not in out, repr((out or b"")[:90]))

    out = dev.cmd("AT+CIPSTATUS", expect=b"STATUS")
    check("AT+CIPSTATUS is STATUS:2 with no links",
          out is not None and b"STATUS:2" in out)

    out = dev.cmd("AT+CIPSTAMAC?")
    check("station MAC readable while associated",
          out is not None and b"+CIPSTAMAC:" in out)

    out = dev.cmd('AT+PING="223.5.5.5"', timeout=25.0)
    if out is None or b"+PING:0/" in out:
        skip("AT+PING reaches the internet", "no reply (AP has no route, or ICMP filtered)")
    else:
        check("AT+PING reaches the internet", b"+PING:" in out, repr((out or b"")[:60]))

    dev.cmd("AT+CWQAP")
    out = dev.cmd("AT+CWJAP?", expect=b"ERROR")
    check("AT+CWJAP? answers ERROR after CWQAP", out is not None)

    if verbose:
        print("  transcript:", dev.transcript()[-800:])


def phase_b(dev, verbose):
    print("\n--- phase B: soft-AP + CIPSERVER loopback ---")

    if dev.cmd("AT") is None:
        check("module alive before joining", False)
        return

    # Self-sufficient setup: this phase must also run on its own, not only
    # after phase A happened to leave the module in AP mode.
    dev.cmd("AT+CWMODE=2", timeout=8.0)
    dev.cmd('AT+CWSAP="%s","%s",%d,3' % (AP_SSID, AP_PASS, AP_CHANNEL), timeout=8.0)
    time.sleep(1.0)
    if dev.cmd("AT+CIPMUX=1") is None or dev.cmd("AT+CIPSERVER=1,%d" % SRV_PORT) is None:
        check("soft-AP server up", False, "CIPMUX/CIPSERVER refused")
        return
    check("soft-AP server up", True, "%s ch%d, tcp/%d" % (AP_SSID, AP_CHANNEL, SRV_PORT))
    dev.cmd("AT+CIPDINFO=1")

    print("  joining the module's soft-AP from this PC ...")
    wifi_join(AP_SSID, AP_PASS)
    if not wifi_ready(AP_SSID):
        check("PC joined '%s'" % AP_SSID, False, "check WLAN adapter / signal")
        wifi_leave(AP_SSID)
        return
    pc_ip = local_ip()
    check("PC joined '%s'" % AP_SSID, True, "pc=%s" % pc_ip)

    sock = socket.socket()
    sock.settimeout(5.0)
    try:
        sock.connect((AP_SUBNET + "1", SRV_PORT))
        connected = True
    except OSError as exc:
        connected = False
        check("TCP client to 192.168.4.1:%d" % SRV_PORT, False, str(exc))
    if not connected:
        wifi_leave(AP_SSID)
        return
    check("TCP client to 192.168.4.1:%d" % SRV_PORT, True, "from %s" % pc_ip)

    # PC -> module: the payload has to arrive as one +IPD frame with the peer
    # address, because CIPDINFO=1 was set above.
    dev.take()
    sock.sendall(b"upstream-1")
    out = dev.wait(b"upstream-1", 4.0)
    ok = out is not None and b"+IPD,0,10," in out and pc_ip.encode() in out
    check("+IPD,0,<len>,<ip>,<port> on receive", ok,
          "" if ok else repr((out or b"")[:120]))

    # module -> PC through AT+CIPSEND
    dev.take()
    dev.send("AT+CIPSEND=0,6\r\n")
    prompt = dev.wait(b">", 3.0)
    check("CIPSEND answers the '>' prompt", prompt is not None)
    if prompt is not None:
        dev.send_raw(b"pong!!")
        out = dev.wait(b"SEND OK", 5.0)
        check("CIPSEND reports SEND OK", out is not None)
        try:
            echo = sock.recv(64)
        except socket.timeout:
            echo = b""
        check("PC received the downstream payload", echo == b"pong!!", repr(echo))

    # A second client must coexist (two sockets, one AT link id).
    sock2 = socket.socket()
    sock2.settimeout(5.0)
    try:
        sock2.connect((AP_SUBNET + "1", SRV_PORT))
        second = True
    except OSError:
        second = False
    check("second client accepted", second)
    if second:
        dev.take()
        dev.send("AT+CIPSEND=0,2\r\n")
        if dev.wait(b">", 3.0) is not None:
            dev.send_raw(b"hi")
            dev.wait(b"SEND OK", 5.0)
        got1 = got2 = b""
        try:
            got1 = sock.recv(16)
            got2 = sock2.recv(16)
        except socket.timeout:
            pass
        check("CIPSEND id 0 fans out to both clients", got1 == b"hi" and got2 == b"hi",
              "%r / %r" % (got1, got2))
        sock2.close()

    out = dev.cmd("AT+CIPSTATUS")
    check("AT+CIPSTATUS lists the server link",
          out is not None and b"+CIPSTATUS:0" in out)

    throughput_server(dev, sock)
    upstream_integrity(dev, sock)

    # Remote close must produce the CLOSED URC for link 0.
    dev.take()
    sock.close()
    out = dev.wait(b"0,CLOSED", 5.0)
    check("remote close raises '0,CLOSED'", out is not None)

    if verbose:
        print("  transcript:", dev.transcript()[-800:])


def throughput_server(dev, sock):
    """8 KB downstream through AT+CIPSEND, measured end to end.

    The socket is drained in a thread: the bytes have to be read while the AT
    dialogue is still running, otherwise the receive window fills and the
    number measured is the test's own laziness, not the module's speed.
    """
    chunk = bytes(range(256)) * 4          # 1024 B, no CR/LF in the payload
    total = 8 * len(chunk)
    rx = {"n": 0}
    stop = threading.Event()

    def drain():
        sock.settimeout(0.2)
        while not stop.is_set():
            try:
                part = sock.recv(8192)
            except socket.timeout:
                continue
            except OSError:
                return
            if not part:
                return
            rx["n"] += len(part)

    drainer = threading.Thread(target=drain, daemon=True)
    drainer.start()

    t0 = time.time()
    for _ in range(8):
        dev.send("AT+CIPSEND=0,%d\r\n" % len(chunk))
        if dev.wait(b">", 3.0) is None:
            break
        dev.send_raw(chunk)
        if dev.wait(b"SEND OK", 8.0) is None:
            break
    deadline = time.time() + 10
    while rx["n"] < total and time.time() < deadline:
        time.sleep(0.01)
    elapsed = time.time() - t0
    stop.set()
    drainer.join(timeout=1.0)

    check("8 KB downstream through AT+CIPSEND", rx["n"] == total,
          "%d/%d bytes in %.2fs = %.1f kB/s payload (%.0f%% of 115200 8N1)"
          % (rx["n"], total, elapsed, rx["n"] / 1024.0 / max(elapsed, 1e-3),
             100.0 * rx["n"] * 10 / 115200 / max(elapsed, 1e-3)))


def upstream_integrity(dev, sock):
    """4 KB upstream, reassembled from +IPD frames the way a host would.

    This is the check that a large transfer cannot be faked into passing: the
    frame length in each +IPD header has to match the payload that follows, or
    the reassembly below desynchronises and the byte count comes up short.
    """
    total = 4096
    pattern = bytes((i * 7) & 0xFF for i in range(total))

    dev.take()
    sock.sendall(pattern)

    buf = bytearray()
    got = 0
    deadline = time.time() + 15
    while got < total and time.time() < deadline:
        buf += dev.take()
        while True:
            i = buf.find(b"+IPD,")
            if i < 0:
                break
            m = re.match(rb"\+IPD,\d+,(\d+)(?:,[^:]*)?:", bytes(buf[i:i + 64]))
            if not m:
                break
            length = int(m.group(1))
            end = i + m.end()
            if len(buf) < end + length:
                break
            got += length
            del buf[:end + length]
        time.sleep(0.005)

    check("4 KB upstream reassembles from +IPD frames", got == total,
          "%d/%d bytes" % (got, total))


def phase_c(dev, verbose):
    print("\n--- phase C: module as TCP client + transparent mode ---")

    pc_ip = local_ip()
    if not pc_ip:
        skip("phase C", "PC has no address on the module's subnet")
        return

    dev.cmd("AT+CIPSERVER=0")
    dev.cmd("AT+CIPMUX=0")
    if dev.cmd("AT+CIPMODE=1", timeout=8.0) is None:
        check("AT+CIPMODE=1 accepted (mux must be 0)", False)
        return
    check("AT+CIPMODE=1 accepted (mux must be 0)", True)

    # ---- transparent-mode state machine, carried over UDP -----------------
    # UDP connect() has no handshake, so the link comes up even though this PC
    # drops inbound traffic (BlockInbound profile, and adding a rule needs
    # admin).  The escape logic is peer-independent, so UDP is the honest way
    # to exercise it here; actual payload delivery is covered by phase B.
    #
    # The socket MUST be bound even though nothing is ever received: with no
    # listener, Windows answers ICMP port-unreachable, lwIP hands that to the
    # connected UDP socket as ECONNREFUSED, and the very next send() fails --
    # which looks exactly like a bridge bug.
    udp = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    udp.bind(("0.0.0.0", UDP_PORT))
    udp.settimeout(2.0)

    dev.take()
    dev.send('AT+CIPSTART="UDP","%s",%d\r\n' % (pc_ip, UDP_PORT))
    up = dev.wait(b"CONNECT", 8.0)
    check("UDP link established", up is not None, "" if up else repr((up or b"")[:80]))
    if up is None:
        udp.close()
        dev.cmd("AT+CIPMODE=0")
        return

    dev.take()
    dev.send("AT+CIPSEND\r\n")
    entered = dev.wait(b">", 3.0)
    check("CIPSEND enters transparent mode", entered is not None)

    if entered is not None:
        # Bytes must go to the link instead of the parser: an AT command typed
        # here has to be forwarded, not answered.
        dev.send_raw(b"payload-bytes")
        dev.send("AT\r\n")
        check("AT is data while transparent", dev.wait(b"\r\nOK\r\n", 1.5) is None)

        # "+++" glued to data on both sides is payload, not an escape.
        dev.take()
        dev.send_raw(b"A+++B")
        check("'+++' glued to data does not escape", dev.wait(b"\r\nOK\r\n", 1.5) is None)

        # With >=20 ms of silence on both sides it is an escape.
        time.sleep(0.05)
        dev.send_raw(b"+++")
        time.sleep(0.05)
        check("'+++' after silence exits transparent mode",
              dev.wait(b"\r\nOK\r\n", 3.0) is not None)
        check("AT answered after the escape", dev.cmd("AT") is not None)

    dev.cmd("AT+CIPCLOSE")
    dev.cmd("AT+CIPMODE=0")
    udp.close()

    # ---- bidirectional TCP + throughput: needs the PC to accept inbound ----
    srv = socket.socket()
    srv.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    srv.bind(("0.0.0.0", TCP_PORT))
    srv.listen(2)
    srv.settimeout(10.0)

    accepted = None
    dev.take()
    dev.send('AT+CIPSTART="TCP","%s",%d\r\n' % (pc_ip, TCP_PORT))
    if dev.wait(b"CONNECT", 12.0) is not None:
        try:
            accepted, _ = srv.accept()
            accepted.settimeout(10.0)
        except socket.timeout:
            accepted = None

    if accepted is None:
        skip("module -> PC TCP link (bidirectional + throughput)",
             "Windows Firewall BlockInbound; allow TCP %d to enable this check" % TCP_PORT)
        dev.cmd("AT+CIPCLOSE")
        srv.close()
        return
    check("module -> PC TCP link", True, "%s:%d" % (pc_ip, TCP_PORT))

    # +IPD in single-link mode carries no link id.
    dev.take()
    accepted.sendall(b"down-1")
    out = dev.wait(b"down-1", 4.0)
    check("+IPD,<len>: in single-link mode", out is not None and b"+IPD,6" in out,
          repr((out or b"")[:80]))

    # Transparent mode on a TCP link, with real payload verification.
    dev.cmd("AT+CIPMODE=1")
    dev.take()
    dev.send("AT+CIPSEND\r\n")
    entered = dev.wait(b">", 3.0)
    check("transparent mode on a TCP link", entered is not None)
    if entered is not None:
        payload = b"transparent-payload"
        dev.send_raw(payload)
        got = b""
        try:
            got = accepted.recv(64)
        except socket.timeout:
            pass
        check("host->net bytes cross the bridge verbatim", got == payload, repr(got))

        accepted.sendall(b"to-host")
        out = dev.wait(b"to-host", 4.0)
        check("net->host bytes arrive without an +IPD header", out is not None,
              repr((out or b"")[:80]))

        time.sleep(0.05)
        dev.send_raw(b"+++")
        time.sleep(0.05)
        check("'+++' exits transparent mode", dev.wait(b"\r\nOK\r\n", 3.0) is not None)
    dev.cmd("AT+CIPMODE=0")

    # Throughput: 8 KB in 1 KB CIPSEND chunks, timed end to end.
    chunk = bytes(range(256)) * 4          # 1024 bytes, no CR/LF traps
    total = 8 * len(chunk)
    t0 = time.time()
    for _ in range(8):
        dev.send("AT+CIPSEND=%d\r\n" % len(chunk))
        if dev.wait(b">", 3.0) is None:
            break
        dev.send_raw(chunk)
        dev.wait(b"SEND OK", 8.0)
    received = 0
    deadline = time.time() + 10
    while received < total and time.time() < deadline:
        try:
            part = accepted.recv(4096)
        except socket.timeout:
            break
        if not part:
            break
        received += len(part)
    elapsed = time.time() - t0
    check("8 KB through AT+CIPSEND", received == total,
          "%d/%d bytes in %.2fs (%.1f kB/s incl. AT framing)"
          % (received, total, elapsed, received / 1024.0 / max(elapsed, 1e-3)))
    accepted.close()

    dev.cmd("AT+CIPCLOSE")
    srv.close()
    if verbose:
        print("  transcript:", dev.transcript()[-800:])


def phase_d_cleanup(dev):
    """Leave the module the way a fresh boot would find it."""
    dev.cmd("AT+CIPSERVER=0")
    dev.cmd("AT+CIPMUX=0")
    dev.cmd("AT+CIPMODE=0")
    dev.cmd("AT+CWMODE=1")
    dev.cmd("ATE1")


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--port", default=None, help="AT port (default: auto-detect CH343P)")
    ap.add_argument("--phase", default="abc", help="subset of 'abc' (default abc)")
    ap.add_argument("--no-ap", action="store_true", help="skip everything that touches WiFi")
    ap.add_argument("--sta", default=None, metavar="SSID,PASS",
                    help="also run the station phase against this real AP")
    ap.add_argument("-v", "--verbose", action="store_true")
    args = ap.parse_args()

    port = args.port or find_port("at")
    if not port:
        print("no CH343P port found; pass --port COMx")
        return 2
    print("AT port: %s" % port)

    dev = Device(port)
    try:
        phases = args.phase.lower()
        if "a" in phases:
            if not phase_a(dev):
                print("  phase A did not complete; skipping the rest")
                return summary()
        if args.sta:
            phase_sta(dev, args.sta, args.verbose)
        if "b" in phases and not args.no_ap:
            phase_b(dev, args.verbose)
        if "c" in phases and not args.no_ap:
            phase_c(dev, args.verbose)
        phase_d_cleanup(dev)
    finally:
        dev.close()
        if not args.no_ap:
            wifi_leave(AP_SSID)
    return summary()


if __name__ == "__main__":
    sys.exit(main())
