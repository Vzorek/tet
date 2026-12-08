# Board-run game with a partial root

The game of the step 10 board run (`tet/devices/semaphore/partial_bench_test.py`), which drives every
partial-root runtime path with the bench console's two buttons. On a `panel`, `tap` counts locally,
adds to the `taps` LVar and sends the request `ring`; the root's `referee` counts it and
pushes a timeline event `rang`, which every panel counts in `heard`. `light` toggles the neighborhood field
`lit` and records what the device hears of the others' in `near`. Outputs are JSON. `sensor`
has only a `generic` device adapter, so a console board assigned it stops with `Error::Setup`, which
the run uses to check the failure log. `test/partial-bench.test.ts` checks the build. Results:
[board run](../../../docs/runtime.md#board-run-2026-12-03).
