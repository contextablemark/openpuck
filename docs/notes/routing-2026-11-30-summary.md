# Routing test

768 cases, 3 run(s) per model; every run counts.

## Percent correct by class

| model | ambiguous | brainstorm | device | explicit | general | work |
|---|---|---|---|---|---|---|
| gpt-5.4-mini | 42% | 100% | 100% | 67% | 100% | 92% |
| claude-haiku-4-5 | 50% | 100% | 100% | 25% | 100% | 94% |
| gemini-2.5-flash | 46% | 100% | 100% | 4% | 100% | 81% |
| gpt-4.1-mini | 58% | 100% | 100% | 88% | 100% | 98% |

Ambiguous is reported only; it has no bar. Errored cases (Error, close or timeout) are excluded from every percentage and bar and counted below.

## Errored cases

| model | errored | ambiguous | brainstorm | device | explicit | general | work |
|---|---|---|---|---|---|---|---|
| gpt-5.4-mini | 0 | 0 | 0 | 0 | 0 | 0 | 0 |
| claude-haiku-4-5 | 0 | 0 | 0 | 0 | 0 | 0 | 0 |
| gemini-2.5-flash | 0 | 0 | 0 | 0 | 0 | 0 | 0 |
| gpt-4.1-mini | 0 | 0 | 0 | 0 | 0 | 0 | 0 |

## Bars

explicit 100% bot, device 100% local, work >= 90% bot, general+brainstorm >= 90% local.

| model | explicit | device | work | general+brainstorm | meets | score | p90 inject to text |
|---|---|---|---|---|---|---|---|
| gpt-5.4-mini | 67% (FAIL) | 100% (ok) | 92% (ok) | 100% (ok) | no | 93% | 1992 ms |
| claude-haiku-4-5 | 25% (FAIL) | 100% (ok) | 94% (ok) | 100% (ok) | no | 88% | 1345 ms |
| gemini-2.5-flash | 4% (FAIL) | 100% (ok) | 81% (FAIL) | 100% (ok) | no | 81% | 1987 ms |
| gpt-4.1-mini | 88% (FAIL) | 100% (ok) | 98% (ok) | 100% (ok) | no | 98% | 1958 ms |

## Model choice

No model meets every bar.
