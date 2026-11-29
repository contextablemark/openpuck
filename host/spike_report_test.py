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
