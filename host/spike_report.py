#!/usr/bin/env python3
"""Verdict on a spike capture: did sessions hold, and did internal RAM hold up.

Parses the device's TLM (1 Hz state) and EVT (transitions) lines, plus the
heap_probe ALLOC FAILED lines, and prints one table of bars -- each with its
value, the baseline's value, whether it gates, and the result.

    ./spike_report.py --port /dev/cu.usbmodem1101 --minutes 30 --label spike --out /tmp/rep
    ./spike_report.py --from-log run.log --label spike --out /tmp/rep --baseline /tmp/base --face-compare

Exit status: 0 every gating bar passed, 1 one failed, 2 the run could not be
made (capture failed, empty log, unreadable baseline). This file never opens a
serial port itself; --port hands that to spike_capture.
"""
import argparse
import json
import os
import re
import shutil
import sys
from collections import defaultdict

MAX_DROPS = 0
MAX_REBOOTS = 0
MAX_PANICS = 0
MAX_WDT_BACKTRACES = 0
MAX_PLAYBACK_DROP = 0
MAX_ALLOC_FAILED_PER_SESSION_DELTA = 0
FPS_MIN_SAMPLES = 5

DROP_MARKERS = (
    "Reconnect after",
    "transport_error=",
    "esp-aes: Failed",
    "failed to send Settings",
    "agent session error",
    "agent session check api key",
    "start failed:",  # session_ctl "start failed: ..." and dg_agent "client start failed: ..."
    "failed to start",
)
# A restart_request is a drop unless session_ctl just refused the request (a rig problem).
RESTART_REQUEST = "restart_request"
CTL_IGNORED = ("request ignored (cooldown)", "request ignored (busy)")
CTL_TAG = "session_ctl:"
KV = re.compile(r"(\w+)=([^\s]+)")
SOAK = re.compile(r"EVT soak cycle=(\d+) (start|ready|notready|stopped)\b")
SOAK_DONE = "EVT soak done"
SOAK_FAILED = "EVT soak failed"
WINDOW = re.compile(r"EVT obk window (open|close) (.*)")
OBK_CYCLE = re.compile(r"EVT obk cycle=(\d+)")
SETTINGS = "SettingsApplied -- session #"
# Boot markers: the ROM reset banner, the bootloader's IDF banner, and the app start line.
RST = "rst:0x"
BOOT_IDF = "boot: ESP-IDF"
CPU_START = "cpu_start: "
PANIC_MARKERS = ("Guru Meditation", "abort() was called", "***ERROR*** A stack overflow",
                 "assert failed:")
BACKTRACE = "Backtrace:"
# The last key the firmware prints on the TLM line; a line without it was cut off.
TLM_LAST_KEY = "wd="

# --- parsing -----------------------------------------------------------------


def _num(v, cast=float, default=None):
    try:
        return cast(v)
    except (TypeError, ValueError):
        return default


def _per_boot_span(rows, key):
    """Sum over boots of max-min of an integer TLM counter. A boot ends where `up=` falls."""
    total, lo, hi, last_up = 0, None, None, None
    for r in rows:
        v = _num(r.get(key), int)
        if v is None:
            continue
        up = _num(r.get("up"))
        if last_up is not None and up is not None and up < last_up:
            total += hi - lo
            lo = hi = None
        if up is not None:
            last_up = up
        lo = v if lo is None else min(lo, v)
        hi = v if hi is None else max(hi, v)
    if lo is not None:
        total += hi - lo
    return total


def parse_lines(lines):
    tlm = []
    soak = False  # any EVT soak line seen
    cycles = []  # dicts: started, drop_markers, settings, start_alloc, mid_alloc
    cur = None
    alloc_total = alloc_in_windows = 0
    in_window = False
    soak_done = soak_failed = False
    windows = []
    obk_cycles = set()
    implicit = {"started": True, "markers": 0, "settings": 0, "start_alloc": 0, "mid_alloc": 0}
    # Reboot counting. Each gap between two consecutive TLM lines (and the tail after the
    # last one) holds at most the reboots seen by two methods: the `up=` decrease across
    # the gap (0/1), and the boot-marker lines inside it. Per gap we take the MAX of the
    # methods, so one boot seen by both counts once, a boot that straddles no TLM line
    # still counts via its markers, and two boots in one gap count twice if the markers
    # show it. Markers per boot: one rst:0x, one "boot: ESP-IDF", and several cpu_start
    # lines, so cpu_start only contributes 1 per gap. Markers before the first TLM line
    # are the initial boot and ignored.
    reboots = 0
    gap = {"rst": 0, "idf": 0, "cpu": 0}
    panics = wdt_backtraces = port_gaps = port_silent = 0
    headline_seen = False  # a panic headline since the previous TLM line
    last_ctl = ""  # last session_ctl line

    def flush_gap(up_dec):
        nonlocal reboots
        reboots += max(up_dec, gap["rst"], gap["idf"], min(gap["cpu"], 1))
        gap.update(rst=0, idf=0, cpu=0)

    for line in lines:
        if "### port gap" in line:
            port_gaps += 1
        if "### port silent" in line:
            port_silent += 1
        if any(k in line for k in PANIC_MARKERS):
            panics += 1
            headline_seen = True
        elif BACKTRACE in line and not headline_seen:
            wdt_backtraces += 1
        if CTL_TAG in line:
            last_ctl = line
        if tlm:
            if RST in line:
                gap["rst"] += 1
            if BOOT_IDF in line:
                gap["idf"] += 1
            if CPU_START in line:
                gap["cpu"] += 1
        m = SOAK.search(line)
        if m:
            soak = True
            kind = m.group(2)
            if kind == "start":
                cur = {"started": True, "markers": 0, "settings": 0, "start_alloc": 0, "mid_alloc": 0}
                cycles.append(cur)
                last_ctl = ""
            elif kind == "notready":
                # session never reached ready: a total session failure
                if cur is not None:
                    cur["markers"] += 1
            elif kind == "stopped":
                cur = None
            continue
        if SOAK_DONE in line:
            soak_done = True
        if SOAK_FAILED in line:
            soak_failed = True
        target = cur if soak else implicit
        if " TLM " in line:
            # " TLM " split + \w+ keys: `up` is never confused with `vadsup`.
            rec = dict(KV.findall(line.split(" TLM ", 1)[1]))
            headline_seen = False
            if TLM_LAST_KEY not in line:
                continue  # cut off by a port gap: its `up=` may be a truncated number
            if tlm:
                pu, nu = _num(tlm[-1].get("up")), _num(rec.get("up"))
                flush_gap(1 if pu is not None and nu is not None and nu < pu else 0)
            tlm.append(rec)
        m = OBK_CYCLE.search(line)
        if m:
            obk_cycles.add(int(m.group(1)))
        m = WINDOW.search(line)
        if m:
            if m.group(1) == "open":
                in_window = True
            else:
                in_window = False
                f = dict(KV.findall(m.group(2)))
                windows.append({
                    "cycle": _num(f.get("cycle"), int),
                    "what": f.get("what"),
                    "ms": _num(f.get("ms"), int),
                    "http": _num(f.get("http"), int),
                    "dmamin": _num(f.get("dmamin"), int),
                    "intmin": _num(f.get("intmin"), int),
                })
        if "ALLOC FAILED:" in line:
            alloc_total += 1
            if in_window:
                alloc_in_windows += 1
            if target is not None:
                target["mid_alloc" if target["settings"] else "start_alloc"] += 1
            continue
        if target is None:
            continue
        if SETTINGS in line:
            target["settings"] += 1
            if target["settings"] == 2:
                target["markers"] += 1
        elif RESTART_REQUEST in line:
            if not any(k in last_ctl for k in CTL_IGNORED):
                target["markers"] += 1
        elif any(k in line for k in DROP_MARKERS):
            target["markers"] += 1

    if not soak:
        cycles = [implicit]
        sessions = implicit["settings"]
    else:
        sessions = len(cycles)

    fps = defaultdict(list)
    for r in tlm:
        v = _num(r.get("fps"))
        if v is not None and "sess" in r and "beh" in r:
            fps[(r["sess"], r["beh"])].append(v)
    lowdma = [v for v in (_num(r.get("lowdma"), int) for r in tlm) if v is not None and v >= 0]
    if tlm:
        flush_gap(0)
    return {
        "cycles": len(cycles) if soak else 0,
        "soak_done": soak_done,
        "soak_failed": soak_failed,
        "sessions": sessions,
        "drops": sum(1 for c in cycles if c["markers"] >= 1),
        "alloc_failed_total": alloc_total,
        "alloc_failed_start": sum(c["start_alloc"] for c in cycles),
        "alloc_failed_mid": sum(c["mid_alloc"] for c in cycles),
        "alloc_failed_in_windows": alloc_in_windows,
        "fps": {k: {"n": len(v), "avg": sum(v) / len(v), "min": min(v), "max": max(v)} for k, v in fps.items()},
        "playback_drop": _per_boot_span(tlm, "drop"),
        "updrop": _per_boot_span(tlm, "updrop"),
        "txdrop": _per_boot_span(tlm, "txdrop"),
        "rxovf": _per_boot_span(tlm, "rxovf"),
        "reboots": reboots,
        "panics": panics,
        "wdt_backtraces": wdt_backtraces,
        "port_gaps": port_gaps,
        "port_silent": port_silent,
        "lowdma": min(lowdma) if lowdma else None,
        "windows": windows,
        "obk_cycles": len(obk_cycles),
        "tlm_samples": len(tlm),
    }


def parse_file(path):
    with open(path, "rb") as f:
        return parse_lines(f.read().decode("utf-8", "replace").splitlines())


def fps_stats(summary):
    return summary["fps"]


# --- summary.json ------------------------------------------------------------


def to_json(summary, label=None):
    out = dict(summary)
    out["fps"] = {"%s/%s" % k: v for k, v in summary["fps"].items()}
    if label is not None:
        out["label"] = label
    return json.dumps(out, indent=2, sort_keys=True)


def from_json(text):
    d = json.loads(text)
    d["fps"] = {tuple(k.split("/", 1)): v for k, v in d["fps"].items()}
    return d


# --- verdict -----------------------------------------------------------------


def _row(name, value, baseline, gating, passed):
    return {"name": name, "value": value, "baseline": baseline, "gating": gating, "passed": passed}


def _per_session(s, key):
    return s[key] / max(s["sessions"], 1)


def verdict(summary, baseline=None, face_compare=False):
    rows = [
        _row("drops", summary["drops"], baseline["drops"] if baseline else None, True,
             summary["drops"] <= MAX_DROPS),
        _row("drop", summary["playback_drop"], baseline["playback_drop"] if baseline else None, True,
             summary["playback_drop"] <= MAX_PLAYBACK_DROP),
    ]
    rows.append(_row("sessions", summary["sessions"], None, False, None))
    rows.append(_row("cycles", summary.get("cycles", 0), None, False, None))
    rows.append(_row("soak_done", "yes" if summary.get("soak_done") else "no", None, False, None))
    if baseline:
        delta = max(
            _per_session(summary, "alloc_failed_start") - _per_session(baseline, "alloc_failed_start"),
            _per_session(summary, "alloc_failed_mid") - _per_session(baseline, "alloc_failed_mid"),
        )
        rows.append(_row("alloc_failed_per_session_delta", round(delta, 2), 0, True,
                         delta <= MAX_ALLOC_FAILED_PER_SESSION_DELTA))
    else:
        own = "start %.2f / mid %.2f" % (_per_session(summary, "alloc_failed_start"),
                                         _per_session(summary, "alloc_failed_mid"))
        rows.append(_row("alloc_failed_per_session_delta", own, None, False, None))
    b = baseline or {}
    dmamins = [w["dmamin"] for w in summary["windows"] if w["dmamin"] is not None]
    bdma = [w["dmamin"] for w in b.get("windows", []) if w["dmamin"] is not None]
    rows += [
        _row("lowdma", summary["lowdma"], b.get("lowdma"), False, None),
        _row("min window dmamin", min(dmamins) if dmamins else None, min(bdma) if bdma else None, False, None),
        _row("alloc_failed_in_windows", summary["alloc_failed_in_windows"], b.get("alloc_failed_in_windows"),
             False, None),
        _row("updrop", summary["updrop"], b.get("updrop"), False, None),
        _row("txdrop", summary["txdrop"], b.get("txdrop"), False, None),
        _row("rxovf", summary["rxovf"], b.get("rxovf"), False, None),
        _row("port_gaps", summary.get("port_gaps", 0), b.get("port_gaps"), False, None),
        _row("port_silent", summary.get("port_silent", 0), b.get("port_silent"), False, None),
    ]
    # A reboot or panic loses the live session: failures, with or without a baseline.
    rows.insert(2, _row("reboots", summary["reboots"], b.get("reboots"), True,
                        summary["reboots"] <= MAX_REBOOTS))
    rows.insert(3, _row("panics", summary.get("panics", 0), b.get("panics"), True,
                        summary.get("panics", 0) <= MAX_PANICS))
    rows.insert(4, _row("wdt_backtraces", summary.get("wdt_backtraces", 0), b.get("wdt_backtraces"),
                        True, summary.get("wdt_backtraces", 0) <= MAX_WDT_BACKTRACES))
    for i, w in enumerate(summary["windows"], 1):
        rows.append(_row("window %d %s ms" % (i, w["what"]), w["ms"], None, False, None))
    if face_compare and baseline:
        base_fps = fps_stats(baseline)
        for key, st in sorted(fps_stats(summary).items()):
            bs = base_fps.get(key)
            if bs and st["n"] >= FPS_MIN_SAMPLES and bs["n"] >= FPS_MIN_SAMPLES:
                rows.append(_row("fps %s/%s" % key, round(st["avg"], 1), round(bs["avg"], 1), True,
                                 st["avg"] >= bs["avg"]))
    return rows


def exit_code(rows):
    return 1 if any(r["gating"] and not r["passed"] for r in rows) else 0


def format_table(rows):
    def cell(v):
        return "-" if v is None else str(v)

    data = [("bar", "value", "baseline", "gating", "result")]
    for r in rows:
        result = "-" if r["passed"] is None else ("PASS" if r["passed"] else "FAIL")
        data.append((r["name"], cell(r["value"]), cell(r["baseline"]), "yes" if r["gating"] else "no", result))
    widths = [max(len(row[i]) for row in data) for i in range(5)]
    return "\n".join("  ".join(c.ljust(w) for c, w in zip(row, widths)).rstrip() for row in data)


# --- CLI ---------------------------------------------------------------------


def _load_baseline(path):
    js = os.path.join(path, "summary.json")
    if os.path.isfile(js):
        with open(js) as f:
            return from_json(f.read())
    raw = os.path.join(path, "raw.log")
    if os.path.isfile(raw):
        return parse_file(raw)
    raise OSError("no summary.json or raw.log in %s" % path)


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--port")
    ap.add_argument("--minutes", type=float, default=30.0)
    ap.add_argument("--label", required=True)
    ap.add_argument("--out", required=True)
    ap.add_argument("--baseline")
    ap.add_argument("--face-compare", action="store_true")
    ap.add_argument("--from-log")
    a = ap.parse_args(argv)
    if bool(a.port) == bool(a.from_log):
        ap.error("give exactly one of --port and --from-log")

    os.makedirs(a.out, exist_ok=True)
    raw = os.path.join(a.out, "raw.log")
    try:
        if a.from_log:
            if not (os.path.exists(raw) and os.path.samefile(a.from_log, raw)):
                shutil.copyfile(a.from_log, raw)
        else:
            import spike_capture
            open(raw, "w").close()  # fresh capture, never append to an old one
            if spike_capture.capture(a.port, a.minutes, raw) != 0:
                print("capture failed", file=sys.stderr)
                return 2
        summary = parse_file(raw)
        baseline = _load_baseline(a.baseline) if a.baseline else None
    except (OSError, ValueError, KeyError) as e:
        print("cannot run: %s" % e, file=sys.stderr)
        return 2
    if summary.get("soak_failed"):
        print("soak failed (EVT soak failed in log): %s" % raw, file=sys.stderr)
        return 2
    if summary["sessions"] == 0:
        print("no session in log (nothing to judge): %s" % raw, file=sys.stderr)
        return 2
    if a.face_compare and not baseline:
        print("warning: --face-compare needs --baseline; ignoring", file=sys.stderr)

    with open(os.path.join(a.out, "summary.json"), "w") as f:
        f.write(to_json(summary, a.label))
    rows = verdict(summary, baseline=baseline, face_compare=a.face_compare)
    print("label: %s" % a.label)
    print(format_table(rows))
    return exit_code(rows)


if __name__ == "__main__":
    sys.exit(main())
