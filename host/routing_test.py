#!/usr/bin/env python3
"""Does the voice model hand the right requests to ask_bot?

    DEEPGRAM_API_KEY=... routing_test.py --settings host/routing/settings.device.json \\
        --models gpt-5.4-mini,claude-haiku-4-5,gemini-2.5-flash,gpt-4.1-mini \\
        --runs 3 --out build/routing/<date> [--utterances host/routing/utterances.tsv] [--limit K]

Each utterance is injected as a typed user turn into a fresh Agent API session
for every model and run. A case is correct when the model called ask_bot
exactly for the utterances labelled "bot". Writes OUTDIR/results.tsv (one row
per case) and OUTDIR/summary.md (per model and class, against the bars).
The key comes from DEEPGRAM_API_KEY and is never printed.
"""
import argparse
import asyncio
import copy
import csv
import json
import math
import os
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
DEFAULT_UTTERANCES = os.path.join(HERE, "routing", "utterances.tsv")
CASE_TIMEOUT = 20

ASK_BOT = {
    "name": "ask_bot",
    "description": "Hand a request about the person's own work (their people, projects, "
                   "documents, email, calendar, how they like things done) to their OpenBot "
                   "Bot, or anything they ask the Bot for by name. Include relevant "
                   "conversation context. Wait for its result before reporting completion. "
                   "Answer ordinary conversation and advice directly.",
    "parameters": {
        "type": "object",
        "properties": {"request": {"type": "string", "minLength": 1, "maxLength": 4000}},
        "required": ["request"],
    },
}

STRIPPED = {"set_name", "reset_name"}

COLUMNS = ["model", "run", "id", "class", "label", "fired", "functions", "request",
           "ms_to_call", "ms_to_text", "cancelled", "refused", "correct", "errored"]
BAD_END = ("Error", "_closed", "Timeout")


def provider_type(model):
    if model.startswith("gpt"):
        return "open_ai"
    if model.startswith("claude"):
        return "anthropic"
    return "google"


def prepare_settings(settings, model):
    out = copy.deepcopy(settings)
    # The greeting plays after SettingsApplied; its ConversationText and
    # AgentAudioDone would end the case before the injected phrase is answered.
    out["agent"].pop("greeting", None)
    think = out["agent"]["think"]
    think["provider"] = {"type": provider_type(model), "model": model}
    funcs = [f for f in think.get("functions", [])
             if f.get("name") not in STRIPPED and f.get("name") != "ask_bot"]
    think["functions"] = funcs + [copy.deepcopy(ASK_BOT)]
    return out


def ms(t):
    return None if t is None else round(t * 1000)


def score_case(events):
    """Reduce one case's events (each with `_t` seconds since the inject) to a row."""
    calls = []
    first_text = None
    cancelled = refused = False
    for e in events:
        t = e.get("type")
        if t == "FunctionCallRequest":
            for f in e.get("functions", []):
                calls.append((e["_t"], f))
        elif t == "FunctionCallCancelled":
            cancelled = True
        elif t == "InjectionRefused":
            refused = True
        elif t == "ConversationText" and e.get("role") == "assistant" and first_text is None:
            first_text = e["_t"]
    ask = next(((t, f) for t, f in calls if f.get("name") == "ask_bot"), None)
    request = None
    if ask:
        try:
            request = json.loads(ask[1].get("arguments") or "{}").get("request")
        except (ValueError, AttributeError):
            request = None
    return {
        "fired": ask is not None and not cancelled,
        "functions": [f.get("name") for _, f in calls],
        "request": request,
        "ms_to_call": ms(ask[0]) if ask and not cancelled else None,
        "ms_to_text": ms(first_text),
        "cancelled": cancelled,
        "refused": refused,
    }


def errored_end(events):
    """The terminal event if the case ended in Error, a close, or a timeout before any
    routing decision was visible (a FunctionCallRequest or an assistant ConversationText);
    else None. A timeout after the decision is scored normally."""
    if not events:
        return None
    last = events[-1]
    t = last.get("type")
    if t in ("Error", "_closed"):
        return last
    if t == "Timeout":
        decided = any(e.get("type") == "FunctionCallRequest"
                      or (e.get("type") == "ConversationText" and e.get("role") == "assistant")
                      for e in events)
        return None if decided else last
    return None


def describe_end(e):
    try:
        import agent_probe as ap
        return ap.describe(None if e.get("type") == "Timeout" else e)
    except ImportError:
        return e.get("type", "?")


def load_utterances(path, limit=None):
    with open(path, newline="") as f:
        rows = list(csv.DictReader(f, delimiter="\t"))
    return rows[:limit] if limit else rows


async def run_case(settings, text):
    import agent_probe as ap  # lazy: needs websockets and a key

    events = []
    ws = None
    tasks = []
    try:
        # Same steps as ap.open_session, inlined so a failure part-way still closes
        # whatever was created.
        ws = await ap.websockets.connect(
            ap.AGENT_URL, additional_headers={"Authorization": f"Token {ap.key()}"},
            max_size=None)
        s = ap.Session(ws)
        tasks.append(asyncio.create_task(s.recv_loop()))
        await s.wait({"Welcome"}, 10)
        await s.send(settings)
        applied = await s.wait({"SettingsApplied"}, 10)
        tasks.append(asyncio.create_task(s.pump()))
        if not applied or applied.get("type") != "SettingsApplied":
            events.append({"type": "Error", "description": ap.describe(applied), "_t": 0})
            return events
        t0 = time.monotonic()
        await s.send({"type": "InjectUserMessage", "content": text})
        deadline = t0 + CASE_TIMEOUT
        while True:
            left = deadline - time.monotonic()
            m = await s.wait({"ConversationText", "FunctionCallRequest", "FunctionCallCancelled",
                              "AgentAudioDone", "InjectionRefused", "Warning"}, left) if left > 0 else None
            if m is None:
                events.append({"type": "Timeout", "_t": time.monotonic() - t0})
                break
            m = dict(m, _t=time.monotonic() - t0)
            events.append(m)
            if m["type"] == "FunctionCallRequest":
                for f in m.get("functions", []):
                    await s.send({"type": "FunctionCallResponse", "id": f["id"],
                                  "name": f["name"],
                                  "content": "started" if f["name"] == "ask_bot" else "ok"})
            elif m["type"] in ("AgentAudioDone", "InjectionRefused", "Error", "_closed"):
                break
    finally:
        for t in tasks:
            t.cancel()
        if ws is not None:
            await ws.close()
    return events


def row_cells(r):
    return ["" if r[k] is None else
            ",".join(r[k]) if k == "functions" else
            str(r[k]).replace("\t", " ").replace("\n", " ")
            for k in COLUMNS]


async def run_all(base, models, runs, cases, results_path=None):
    rows = []
    f = None
    w = None
    if results_path:
        f = open(results_path, "w", newline="")
        w = csv.writer(f, delimiter="\t", lineterminator="\n")
        w.writerow(COLUMNS)
        f.flush()
    try:
        for model in models:
            cfg = prepare_settings(base, model)
            for run in range(1, runs + 1):
                for c in cases:
                    try:
                        events = await run_case(cfg, c["text"])
                    except Exception as e:
                        events = [{"type": "Error", "description": repr(e), "_t": 0}]
                    r = score_case(events)
                    end = errored_end(events)
                    row = {"model": model, "run": run, "id": c["id"], "class": c["class"],
                           "label": c["label"], **r,
                           "correct": (c["label"] == "bot") == r["fired"],
                           "errored": end is not None}
                    rows.append(row)
                    if end is not None:
                        print(f"ERRORED {model} run{run} {c['id']}: {describe_end(end)}",
                              file=sys.stderr, flush=True)
                    # A provider's own reason (a 429, billing_not_active ...) arrives
                    # only as a Warning before FAILED_TO_THINK, or before a fallback.
                    for e in events:
                        if e.get("type") == "Warning":
                            print(f"WARNING {model} run{run} {c['id']}: "
                                  f"{' '.join(str(e.get('description', '')).split())[:300]}",
                                  file=sys.stderr, flush=True)
                    if w:
                        w.writerow(row_cells(row))
                        f.flush()
                    print(f"{model} run{run} {c['id']} fired={r['fired']} "
                          f"correct={row['correct']} errored={row['errored']}", flush=True)
    finally:
        if f:
            f.close()
    return rows


def write_results(path, rows):
    with open(path, "w", newline="") as f:
        w = csv.writer(f, delimiter="\t", lineterminator="\n")
        w.writerow(COLUMNS)
        for r in rows:
            w.writerow(row_cells(r))


def pct(rows):
    """Percent correct over cases that completed; errored cases are excluded."""
    rows = [r for r in rows if not r.get("errored")]
    return 100.0 * sum(r["correct"] for r in rows) / len(rows) if rows else None


def n_errored(rows):
    return sum(1 for r in rows if r.get("errored"))


def p90(values):
    v = sorted(values)
    return v[max(0, math.ceil(0.9 * len(v)) - 1)] if v else None


# (name, classes covered, minimum % correct)
BARS = [("explicit", ("explicit",), 100.0),
        ("device", ("device",), 100.0),
        ("work", ("work",), 90.0),
        ("general+brainstorm", ("general", "brainstorm"), 90.0)]


def evaluate(rows, models):
    result = {}
    for m in models:
        mine = [r for r in rows if r["model"] == m]
        bars = []
        for name, classes, need in BARS:
            got = pct([r for r in mine if r["class"] in classes])
            bars.append((name, got, need, got is not None and got >= need))
        scored = [r for r in mine if r["class"] != "ambiguous"]
        result[m] = {
            "bars": bars,
            "meets": all(b[3] for b in bars),
            "score": pct(scored),
            "errored": n_errored(mine),
            "p90": p90([r["ms_to_text"] for r in mine if r["ms_to_text"] is not None]),
        }
    return result


def fmt(x, suffix="%"):
    return "-" if x is None else f"{x:.0f}{suffix}"


def write_summary(path, rows, models, runs):
    ev = evaluate(rows, models)
    classes = sorted({r["class"] for r in rows})
    out = ["# Routing test", "",
           f"{len(rows)} cases, {runs} run(s) per model; every run counts.", "",
           "## Percent correct by class", "",
           "| model | " + " | ".join(classes) + " |",
           "|---|" + "---|" * len(classes)]
    for m in models:
        cells = [fmt(pct([r for r in rows if r["model"] == m and r["class"] == c]))
                 for c in classes]
        out.append(f"| {m} | " + " | ".join(cells) + " |")
    out += ["", "Ambiguous is reported only; it has no bar. Errored cases (Error, close or "
            "timeout) are excluded from every percentage and bar and counted below.", "",
            "## Errored cases", "",
            "| model | errored | " + " | ".join(classes) + " |",
            "|---|---|" + "---|" * len(classes)]
    for m in models:
        cells = [str(n_errored([r for r in rows if r["model"] == m and r["class"] == c]))
                 for c in classes]
        out.append(f"| {m} | {ev[m]['errored']} | " + " | ".join(cells) + " |")
    out += ["",
            "## Bars", "",
            "explicit 100% bot, device 100% local, work >= 90% bot, "
            "general+brainstorm >= 90% local.", "",
            "| model | " + " | ".join(b[0] for b in BARS) + " | meets | score | p90 inject to text |",
            "|---|" + "---|" * (len(BARS) + 3)]
    for m in models:
        e = ev[m]
        cells = [f"{fmt(g)} ({'ok' if ok else 'FAIL'})" for _, g, _, ok in e["bars"]]
        out.append(f"| {m} | " + " | ".join(cells) +
                   f" | {'yes' if e['meets'] else 'no'} | {fmt(e['score'])} | {fmt(e['p90'], ' ms')} |")
    passing = [m for m in models if ev[m]["meets"]]
    out += ["", "## Model choice", ""]
    if passing:
        best = min(passing, key=lambda m: (-ev[m]["score"],
                                           ev[m]["p90"] if ev[m]["p90"] is not None else math.inf))
        out.append(f"**{best}**: highest score among models meeting every bar "
                   "(ties go to the lowest p90 inject to first assistant text).")
    else:
        out.append("No model meets every bar.")
    with open(path, "w") as f:
        f.write("\n".join(out) + "\n")


def main():
    ap_ = argparse.ArgumentParser(description=__doc__,
                                  formatter_class=argparse.RawDescriptionHelpFormatter)
    ap_.add_argument("--settings", required=True)
    ap_.add_argument("--models", required=True)
    ap_.add_argument("--runs", type=int, default=3)
    ap_.add_argument("--out", required=True)
    ap_.add_argument("--utterances", default=DEFAULT_UTTERANCES)
    ap_.add_argument("--limit", type=int)
    args = ap_.parse_args()

    if not os.environ.get("DEEPGRAM_API_KEY", "").strip():
        sys.exit("DEEPGRAM_API_KEY is not set or empty")
    try:
        import websockets  # noqa: F401  # a missing module would error all 770 cases one by one
    except ImportError:
        sys.exit("the websockets module is missing: python3 -m pip install websockets")
    sys.path.insert(0, HERE)
    with open(args.settings) as f:
        base = json.load(f)
    models = [m for m in args.models.split(",") if m]
    cases = load_utterances(args.utterances, args.limit)
    os.makedirs(args.out, exist_ok=True)
    rows = asyncio.run(run_all(base, models, args.runs, cases,
                               os.path.join(args.out, "results.tsv")))
    write_summary(os.path.join(args.out, "summary.md"), rows, models, args.runs)
    print(f"wrote {args.out}/results.tsv and summary.md")


if __name__ == "__main__":
    main()
