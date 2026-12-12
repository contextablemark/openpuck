import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

import spike_report as sr  # noqa: E402

TESTDATA = os.path.join(os.path.dirname(os.path.abspath(__file__)), "testdata", "spike")


def _log(name):
    return os.path.join(TESTDATA, name)


def test_counts_drop_on_second_settings_applied():
    lines = [
        "I (100) spike_soak: EVT soak cycle=1 start",
        "I (900) dg_agent: SettingsApplied -- session #1 is live",
        "I (5000) dg_agent: SettingsApplied -- session #2 is live",
        "I (9000) spike_soak: EVT soak cycle=1 stopped t=8900",
    ]
    assert sr.parse_lines(lines)["drops"] == 1


def test_alloc_failed_attributed_to_open_window():
    lines = [
        "I (100) spike_soak: EVT soak cycle=1 start",
        "I (900) dg_agent: SettingsApplied -- session #1 is live",
        "I (1000) obk_spike: EVT obk window open cycle=1 what=send",
        "E heap_probe: ALLOC FAILED: 1630 bytes caps=0x0000080c from heap_caps_malloc | int free=9743 largest=7680 | dma free=2003 largest=1472",
        "I (1800) obk_spike: EVT obk window close cycle=1 what=send ms=812 http=202 dmamin=1408 intmin=7680",
        "E heap_probe: ALLOC FAILED: 1630 bytes caps=0x0000080c from heap_caps_malloc | int free=9743 largest=7680 | dma free=2003 largest=1472",
        "I (9000) spike_soak: EVT soak cycle=1 stopped t=8900",
    ]
    s = sr.parse_lines(lines)
    assert s["alloc_failed_total"] == 2
    assert s["alloc_failed_in_windows"] == 1

    s = sr.parse_file(_log("sanity-cycle01.log"))
    assert s["sessions"] == 1
    assert s["drops"] == 0
    assert s["alloc_failed_total"] == 4
    assert s["alloc_failed_in_windows"] == 0


def test_fps_grouped_by_sess_and_beh():
    s = sr.parse_file(_log("sanity-cycle01.log"))
    assert abs(sr.fps_stats(s)[("ready", "LISTENING")]["avg"] - 16.4) <= 0.2


def test_baseline_delta():
    sanity = sr.parse_file(_log("sanity-cycle01.log"))
    cycle03 = sr.parse_file(_log("baseline-cycle03.log"))

    rows = sr.verdict(cycle03, baseline=sanity)
    row = next(r for r in rows if r["name"] == "alloc_failed_per_session_delta")
    assert row["gating"] is True
    assert row["passed"] is True

    rows = sr.verdict(sanity, baseline=cycle03)
    row = next(r for r in rows if r["name"] == "alloc_failed_per_session_delta")
    assert row["passed"] is False
    assert sr.exit_code(rows) == 1


def test_notready_counts_as_drop():
    lines = [
        "I (100) spike_soak: EVT soak cycle=1 start",
        "I (20100) spike_soak: EVT soak cycle=1 notready t=20000",
        "I (20200) spike_soak: EVT soak cycle=1 stopped t=20100",
    ]
    assert sr.parse_lines(lines)["drops"] == 1


def test_no_session_exits_2(tmp_path):
    out = str(tmp_path / "o")
    assert sr.main(["--from-log", _log("boot1.log"), "--label", "B", "--out", out]) == 2
    out2 = str(tmp_path / "o2")
    assert sr.main(["--from-log", _log("sanity-cycle01.log"), "--label", "T", "--out", out2]) == 0
    # in-place re-analysis
    assert sr.main(["--from-log", os.path.join(out2, "raw.log"), "--label", "T", "--out", out2]) == 0


def _row(rows, name):
    return next(r for r in rows if r["name"] == name)


def test_reboot_is_gating():
    lines = [
        "I (100) spike_soak: EVT soak cycle=1 start",
        "I (1000) main: TLM up=10.0 sess=ready beh=LISTENING vadsup=500 fps=16.0 wd=0",
        "I (500) main: TLM up=0.5 sess=ready beh=LISTENING vadsup=3 fps=16.0 wd=0",
        "I (9000) spike_soak: EVT soak cycle=1 stopped t=8900",
    ]
    s = sr.parse_lines(lines)
    assert s["reboots"] == 1
    rows = sr.verdict(s)
    row = _row(rows, "reboots")
    assert row["gating"] is True
    assert row["passed"] is False
    assert sr.exit_code(rows) == 1


def test_boot_markers_count_once_with_up_decrease():
    tlm1 = "I (1000) main: TLM up=10.0 vadsup=5 wd=0"
    tlm2 = "I (500) main: TLM up=0.5 vadsup=3 wd=0"
    boot = ["rst:0x3 (SW_RESET)", "I (30) boot: ESP-IDF v5", "I (40) cpu_start: App"]
    assert sr.parse_lines([tlm1] + boot + [tlm2])["reboots"] == 1
    # no TLM line straddles the reboot (up keeps rising)
    assert sr.parse_lines([tlm1] + boot + ["I (900) main: TLM up=20.0 wd=0"])["reboots"] == 1
    # initial boot before the first TLM is not a reboot
    assert sr.parse_lines(boot + [tlm1])["reboots"] == 0


def test_vadsup_not_uptime():
    s = sr.parse_lines(["I (1) main: TLM up=5.0 vadsup=999 fps=1 wd=0"])
    assert s["reboots"] == 0
    assert float(sr.parse_lines.__globals__["KV"].findall("TLM up=5.0 vadsup=999 wd=0")[0][1]) == 5.0


def test_panic_is_gating():
    lines = ["I (1) spike_soak: EVT soak cycle=1 start",
             "Guru Meditation Error: Core  1 panic'ed (LoadProhibited)"]
    rows = sr.verdict(sr.parse_lines(lines))
    row = _row(rows, "panics")
    assert row["gating"] is True and row["passed"] is False
    assert sr.exit_code(rows) == 1


def test_port_gaps_and_silent_counted():
    s = sr.parse_lines(["### port gap 3.2 s", "### port silent 20 s, reopened", "### port gap 1 s"])
    assert (s["port_gaps"], s["port_silent"]) == (2, 1)


def test_panic_counted_once_and_wdt_backtrace_labelled():
    guru = "Guru Meditation Error: Core  1 panic'ed (LoadProhibited)"
    bt = "Backtrace: 0x4008a2b1:0x3ffb1f50"
    s = sr.parse_lines(["I (1) main: TLM up=1.0 wd=0", guru, bt])
    assert (s["panics"], s["wdt_backtraces"]) == (1, 0)
    s = sr.parse_lines(["I (1) main: TLM up=1.0 wd=0", bt])
    assert (s["panics"], s["wdt_backtraces"]) == (0, 1)
    rows = sr.verdict(s)
    assert _row(rows, "wdt_backtraces")["gating"] is True
    assert sr.exit_code(rows) == 1
    # a headline before an earlier TLM line does not excuse a later lone backtrace
    s = sr.parse_lines([guru, bt, "I (2) main: TLM up=2.0 wd=0", bt])
    assert (s["panics"], s["wdt_backtraces"]) == (1, 1)


def test_assert_failed_counts_as_panic_not_wdt():
    s = sr.parse_lines(["I (1) main: TLM up=1.0 wd=0",
                        "assert failed: foo bar.c:12 (x)",
                        "Backtrace: 0x4037a2b1:0x3ffb1f50"])
    assert (s["panics"], s["wdt_backtraces"]) == (1, 0)


def test_cut_off_tlm_line_is_not_a_reboot():
    lines = [
        "I (1000) main: TLM up=1234.5 sess=ready wd=0",
        "I (2000) main: TLM up=12",
        "### port gap 1.0 s",
        "I (3000) main: TLM up=1236.5 sess=ready wd=0",
    ]
    assert sr.parse_lines(lines)["reboots"] == 0


def _soak(*mid):
    return (["I (1) spike_soak: EVT soak cycle=1 start"] + list(mid)
            + ["I (9) spike_soak: EVT soak cycle=1 stopped t=8"])


def test_failed_start_counts_as_drop():
    assert sr.parse_lines(_soak("E (5) session_ctl: start failed: ESP_FAIL"))["drops"] == 1
    assert sr.parse_lines(_soak("E (5) dg_agent: client start failed: ESP_FAIL"))["drops"] == 1
    assert sr.parse_lines(_soak("E (5) x: failed to start thing"))["drops"] == 1


def test_restart_request_drop_unless_request_ignored():
    rr = "I (6) spike_soak: EVT soak cycle=1 restart_request n=1"
    for why in ("cooldown", "busy"):
        ign = "I (5) session_ctl: request ignored (%s)" % why
        assert sr.parse_lines(_soak(ign, rr))["drops"] == 0
    assert sr.parse_lines(_soak("I (5) session_ctl: connecting", rr))["drops"] == 1
    assert sr.parse_lines(_soak(rr))["drops"] == 1
