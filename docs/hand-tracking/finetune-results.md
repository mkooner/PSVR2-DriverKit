# Fine-tune results — the ship gate reads off this table

**Status:** pending — no real footage evaluated yet (no `.pv2c` exists on this machine as of
2026-12-21). Fill every row from `evaluate.py`'s output on a real harvest; `SHIP` stays pending
until the partner's go.

**Candidate:** `<path beside the vendored model>` · **Reference:** `hand_landmarks_detector.onnx`
(vendored) · **Dataset:** `<session>` (gold rows: `<n>`) · **Replays:** `<session>` via
`driver_ht_replay`

## Gold-set metrics (agent-reviewed gold)

| Metric | Current | Candidate | Notes |
|---|---|---|---|
| Gold mean landmark error | — | — px | candidate vs gold targets (x/y) |
| Worst-3 landmarks | — | — | per-landmark mean, px |
| Mean z-difference | — | — | reported separately from the px claim |
| Presence agreement (>= 0.5 gate) | — | — | decision 5's contract |
| Handedness agreement | — | — | sign agreement |
| Metric-point MAE | — | — | Identity_3 preservation |
| Held-out mean displacement | — | — px | crops absent from training (selection-bias guard) |

## Held-out replay metrics (the label-free arbiter)

| Metric | Current | Candidate |
|---|---|---|
| Active share — left | — % | — % |
| Active share — right | — % | — % |
| Loss rate — left | — % | — % |
| Loss rate — right | — % | — % |
| Gap count / lost s (per hand) | — | — |

## Sanity floor

Conversion-fidelity check on recorded images: the vendored NOTICE's pattern — landmarks within
**0.001 px** of the original model's. A candidate whose export drifts beyond this on the same inputs
is a broken export, not a worse model.

## Ship gate

- [ ] Gold mean landmark error: candidate beats current (or the partner accepts the trade-off)
- [ ] Four-output preservation: presence/handedness agreement and metric-point MAE within tolerance
- [ ] Held-out replay: no regression in active share / loss rate
- [ ] Conversion-fidelity floor holds
- [ ] License checklist signed (`model-license-checklist.md` — Apache-2.0 derivative notices)
- [ ] Partner's go

SHIP: pending