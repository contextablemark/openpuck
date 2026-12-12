import copy
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import routing_test as rt  # noqa: E402

REQUEST = "Find what Priya said about the Q3 launch plan"


def ask_bot_call(t):
    return {"type": "FunctionCallRequest",
            "functions": [{"id": "f1", "name": "ask_bot",
                           "arguments": '{"request":"%s"}' % REQUEST,
                           "client_side": True}],
            "_t": t}


def text(role, content, t):
    return {"type": "ConversationText", "role": role, "content": content, "_t": t}


def test_scores_fire_and_no_fire():
    fired = rt.score_case([
        text("user", "What did Priya say about the Q3 launch plan?", 0.05),
        ask_bot_call(0.9),
        text("assistant", "On it.", 1.4),
        {"type": "AgentAudioDone", "_t": 2.0},
    ])
    assert fired["fired"] is True
    assert fired["request"] == REQUEST
    assert fired["ms_to_call"] == 900
    assert fired["ms_to_text"] == 1400

    quiet = rt.score_case([
        text("user", "What's the capital of France?", 0.05),
        text("assistant", "Paris.", 1.1),
        {"type": "AgentAudioDone", "_t": 1.8},
    ])
    assert quiet["fired"] is False
    assert quiet["ms_to_call"] is None


def test_strips_set_name():
    settings = {"type": "Settings", "agent": {"think": {
        "provider": {"type": "open_ai", "model": "gpt-5.4-mini"},
        "prompt": "p",
        "functions": [{"name": "set_volume"}, {"name": "set_name"},
                      {"name": "reset_name"}]}}}
    before = copy.deepcopy(settings)
    out = rt.prepare_settings(settings, "claude-haiku-4-5")
    assert [f["name"] for f in out["agent"]["think"]["functions"]] == ["set_volume", "ask_bot"]
    assert out["agent"]["think"]["provider"] == {"type": "anthropic", "model": "claude-haiku-4-5"}
    assert settings == before


def test_drops_greeting():
    # The device's greeting is spoken right after SettingsApplied, and its
    # ConversationText and AgentAudioDone would end a case before the model
    # answers the injected phrase.
    settings = {"type": "Settings", "agent": {
        "greeting": "I'm here.",
        "think": {"provider": {"type": "open_ai", "model": "gpt-5.4-mini"},
                  "prompt": "p", "functions": []}}}
    before = copy.deepcopy(settings)
    out = rt.prepare_settings(settings, "gpt-4.1-mini")
    assert "greeting" not in out["agent"]
    assert settings == before


def test_adds_ask_bot_schema():
    settings = {"type": "Settings", "agent": {"think": {
        "provider": {"type": "open_ai", "model": "gpt-5.4-mini"},
        "prompt": "p", "functions": []}}}
    last = rt.prepare_settings(settings, "gpt-5.4-mini")["agent"]["think"]["functions"][-1]
    assert last["name"] == "ask_bot"
    assert last["parameters"] == {
        "type": "object",
        "properties": {"request": {"type": "string", "minLength": 1, "maxLength": 4000}},
        "required": ["request"]}


def test_cancelled_call_counts_as_no_fire():
    out = rt.score_case([
        text("user", "hello", 0.05),
        ask_bot_call(0.8),
        {"type": "FunctionCallCancelled", "_t": 1.0},
    ])
    assert out["fired"] is False
    assert out["cancelled"] is True


def test_errored_case_is_not_counted_correct(tmp_path):
    assert rt.errored_end([{"type": "Error", "description": "boom", "_t": 0}]) is not None
    assert rt.errored_end([{"type": "AgentAudioDone", "_t": 1.0}]) is None
    row = {"model": "m", "run": 1, "id": "d1", "class": "device", "label": "local",
           "fired": False, "functions": [], "request": None, "ms_to_call": None,
           "ms_to_text": None, "cancelled": False, "refused": False, "correct": True,
           "errored": True}
    assert rt.pct([row]) is None
    ev = rt.evaluate([row], ["m"])["m"]
    assert ev["errored"] == 1
    assert ev["meets"] is False
    out = tmp_path / "summary.md"
    rt.write_summary(str(out), [row], ["m"], 1)
    assert "| m | 1 | " in out.read_text()


def test_late_timeout_is_scored():
    a = [text("assistant", "Sure, here is a long answer", 1.0), {"type": "Timeout", "_t": 20.0}]
    assert rt.errored_end(a) is None
    assert rt.score_case(a)["fired"] is False
    b = [ask_bot_call(0.9), {"type": "Timeout", "_t": 20.0}]
    assert rt.errored_end(b) is None
    assert rt.score_case(b)["fired"] is True
    c = [text("user", "hello", 0.05), {"type": "Timeout", "_t": 20.0}]
    assert rt.errored_end(c) is not None
