#!/usr/bin/env python3
"""Listen-only serial recorder for the spike soak.

Appends every decoded line from the board's USB-Serial-JTAG port to a raw log
and echoes it to stdout. It never resets the board and never drives DTR/RTS.
If the port vanishes it retries every second and notes the gap in the log.

    spike_capture.py PORT MINUTES RAW
"""
import sys
import time

DONE_MARKER = "EVT soak done"


def capture(port: str, minutes: float, raw_path: str) -> int:
    """Record `port` into `raw_path` for `minutes`. Return 0, or 2 if the port
    never opened or nothing was captured."""
    try:
        import serial
    except ImportError as e:
        print(f"spike_capture: pyserial not available ({e})", file=sys.stderr)
        return 2

    deadline = time.monotonic() + minutes * 60
    ser = None
    opened_once = False
    gap_start = None
    captured = 0
    done = False
    buf = b""

    with open(raw_path, "a", encoding="utf-8") as raw:
        while not done and time.monotonic() < deadline:
            if ser is None:
                try:
                    ser = serial.Serial(port, 115200, timeout=0.2)
                except (serial.SerialException, OSError):
                    if opened_once and gap_start is None:
                        gap_start = time.monotonic()
                    time.sleep(1.0)
                    continue
                if gap_start is not None:
                    raw.write(f"### port gap {time.monotonic() - gap_start:.1f} s\n")
                    raw.flush()
                    gap_start = None
                opened_once = True
                buf = b""
            try:
                buf += ser.read(4096)
            except (serial.SerialException, OSError):
                try:
                    ser.close()
                except (serial.SerialException, OSError):
                    pass
                ser = None
                gap_start = time.monotonic()
                time.sleep(1.0)
                continue
            while b"\n" in buf:
                line, buf = buf.split(b"\n", 1)
                text = line.decode("utf-8", "replace").rstrip("\r")
                raw.write(text + "\n")
                raw.flush()
                print(text, flush=True)
                captured += 1
                if DONE_MARKER in text:
                    done = True
                    break

    if ser is not None:
        try:
            ser.close()
        except (serial.SerialException, OSError):
            pass
    return 0 if opened_once and captured else 2


if __name__ == "__main__":
    if len(sys.argv) != 4:
        print(__doc__, file=sys.stderr)
        sys.exit(2)
    sys.exit(capture(sys.argv[1], float(sys.argv[2]), sys.argv[3]))
