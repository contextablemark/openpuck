#!/usr/bin/env python3
"""Listen-only serial recorder for the spike soak.

Appends every decoded line from the board's USB-Serial-JTAG port to a raw log
and echoes it to stdout. It never resets the board: it holds DTR and RTS high
together (the OS default on open), never the reset combination (RTS high with
DTR low), and never calls esptool. If the port vanishes it retries every second
and notes the gap in the log; a partial line is kept as its own line. SILENCE_S of
no bytes is treated the same way (close, reopen, note "port silent").

    spike_capture.py PORT MINUTES RAW
"""
import sys
import time

DONE_MARKER = "EVT soak done"
# The firmware prints a TLM line every second. After a chip reset the port
# re-enumerates and a reader that kept it open gets no bytes and no error, so
# this much silence is treated as a lost port.
SILENCE_S = 5.0


def _open(serial, port: str):
    """Open `port` in the OS's own open state: DTR and RTS both high. Never RTS
    high with DTR low, which is USB-Serial-JTAG's reset. Do not set either line
    False before open(): that would pass through the reset state."""
    s = serial.Serial()
    s.port = port
    s.baudrate = 115200
    s.timeout = 0.2
    s.dtr = True
    s.rts = True
    s.open()
    return s


def capture(port: str, minutes: float, raw_path: str, silence_s: float = SILENCE_S) -> int:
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
    gap_kind = "gap"  # "gap" or "silent": which note to write on reopen
    last_byte = time.monotonic()
    captured = 0
    done = False
    buf = b""

    with open(raw_path, "a", encoding="utf-8") as raw:

        def emit(text: str) -> None:
            nonlocal captured
            raw.write(text + "\n")
            raw.flush()
            print(text, flush=True)
            captured += 1

        def flush_partial() -> None:
            nonlocal buf
            if buf:
                emit(buf.decode("utf-8", "replace").rstrip("\r"))
                buf = b""

        while not done and time.monotonic() < deadline:
            if ser is None:
                try:
                    ser = _open(serial, port)
                except (serial.SerialException, OSError):
                    if opened_once and gap_start is None:
                        gap_start = time.monotonic()
                    time.sleep(1.0)
                    continue
                if gap_start is not None:
                    if gap_kind == "silent":
                        raw.write(f"### port silent {time.monotonic() - gap_start:.1f} s, reopened\n")
                    else:
                        raw.write(f"### port gap {time.monotonic() - gap_start:.1f} s\n")
                    raw.flush()
                    gap_start = None
                opened_once = True
                last_byte = time.monotonic()
            try:
                chunk = ser.read(4096)
            except (serial.SerialException, OSError):
                try:
                    ser.close()
                except (serial.SerialException, OSError):
                    pass
                ser = None
                flush_partial()
                gap_start = time.monotonic()
                gap_kind = "gap"
                time.sleep(1.0)
                continue
            if chunk:
                buf += chunk
                last_byte = time.monotonic()
            elif time.monotonic() - last_byte >= silence_s:
                try:
                    ser.close()
                except (serial.SerialException, OSError):
                    pass
                ser = None
                flush_partial()
                gap_start = last_byte
                gap_kind = "silent"
                time.sleep(1.0)
                continue
            while b"\n" in buf:
                line, buf = buf.split(b"\n", 1)
                text = line.decode("utf-8", "replace").rstrip("\r")
                emit(text)
                if DONE_MARKER in text:
                    done = True
                    break

        flush_partial()
        if gap_start is not None:
            raw.write(f"### port {'silent' if gap_kind == 'silent' else 'gap'} "
                      f"{time.monotonic() - gap_start:.1f} s (port did not return)\n")
            raw.flush()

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
