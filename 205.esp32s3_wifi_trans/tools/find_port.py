"""Print the COM port of the board, selected by USB VID:PID.

The board has two USB connectors and they are *not* interchangeable:

  USB1  -> CH343P bridge          VID:PID 1A86:55D3   AT command channel
  USB2  -> ESP32-S3 USB-OTG       VID:PID 303A:1001   console / logs

`esptool` needs the CH343P port (its DTR/RTS lines are wired to the auto-reset
transistors).  `idf.py monitor` wants the native-USB port, because that is where
the console is configured to go.

Prints exactly one port name on stdout so it can be captured in a batch `for`
loop; everything else goes to stderr.

Usage:
    python tools/find_port.py --at        # CH343P, for flashing
    python tools/find_port.py --console   # native USB, for monitor
    python tools/find_port.py --list
"""
import sys

AT_VID_PID = (0x1A86, 0x55D3)        # CH343P
CONSOLE_VID_PID = (0x303A, 0x1001)   # ESP32-S3 USB-Serial-JTAG


def ports():
    from serial.tools import list_ports
    return list(list_ports.comports())


def match(want):
    found = [p for p in ports() if (p.vid, p.pid) == want]
    if not found:
        return None
    # Stable order: the lowest COM number is the one Windows enumerated first,
    # which is the port that was present at boot.
    found.sort(key=lambda p: p.device)
    return found[0].device


def main(argv):
    if "--list" in argv:
        for p in ports():
            print("%-8s %s  [%04X:%04X]" % (p.device, p.description,
                                            p.vid or 0, p.pid or 0))
        return 0

    if "--console" in argv:
        port = match(CONSOLE_VID_PID)
        what = "USB-Serial-JTAG (console)"
    elif "--at" in argv:
        port = match(AT_VID_PID)
        what = "CH343P (AT channel)"
    else:
        sys.stderr.write(__doc__)
        return 2

    if not port:
        sys.stderr.write("no %s port found\n" % what)
        return 1
    print(port)
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
