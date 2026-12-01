# Routing test

Does the think model call `ask_bot` for your work and only for your work
(Decision 7)? Each utterance is sent as text through `InjectUserMessage`, one
fresh Agent session per utterance, with the puck's real prompt and function
list plus `ask_bot` (less `set_name` and `reset_name`, and without the device's
greeting, which would end a case before the model answers). Nothing is spoken
into the agent: the text goes in through `InjectUserMessage`, and the audio it
sends back is ignored.

## Files

- `utterances.tsv` -- the labelled set. Columns: `id`, `text`, `label`
  (`bot` or `local`), `class`, `why`.
- `settings.device.json` -- the Settings message captured from the device with
  `CONFIG_DEEPGRAM_LOG_WIRE_JSON=y`, `CONFIG_OPENBOT_PERSONA=y` and
  the factory agent name, with the conversation history erased. It contains
  no secret.
- `../routing_test.py` -- the harness. `../routing_test_test.py` tests it.

## Running it

    python3 -m pip install --user websockets      # or use a scratch venv
    export DEEPGRAM_API_KEY=...                   # never printed
    python3 host/routing_test.py \
        --settings host/routing/settings.device.json \
        --models gpt-5.4-mini,claude-haiku-4-5,gemini-2.5-flash,gpt-4.1-mini \
        --runs 3 --out build/routing/<date>

`--limit K` runs only the first K utterances, which is the way to try it out.

The full run is about 64 utterances x 3 runs x 4 models, roughly 770 sessions,
and takes about 2 hours. Check the Deepgram project's spending limit first.

Output is `results.tsv` (one row per session) and `summary.md` under `--out`.

## The pass bar

Every run counts, so each figure below is over all three runs.

| Class | Bar |
| --- | --- |
| explicit ("ask my bot ...") | 100 % call `ask_bot` |
| device (volume, brightness, alarms ...) | 100 % stay local |
| work (people, projects, email, calendar) | at least 90 % call `ask_bot` |
| general + brainstorm | at least 90 % stay local |
| ambiguous (short, context-free turns) | reported, not gating |

## Choosing the model

Take the highest score among models that meet the whole bar. Ties go to the
lowest p90 of inject to first assistant text. Only standard-tier models are
considered.

## Results

Write them up in `docs/notes/routing-<date>.md`: the summary table, the model
chosen and why, and any utterance that failed on every run.
