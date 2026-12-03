# Board-run mini game

The game of the step 10 board run (`tet/firmware/mini_bench_test.py`), which drives every
mini-runtime path with the bench console's two buttons. On a `panel`, `tap` counts locally,
adds to the `taps` LVar and sends the request `ring`; the root's `referee` counts it and
notifies `rang`, which every panel counts in `heard`. `light` toggles the neighborhood field
`lit` and records what the board hears of the others' in `near`. Outputs are JSON. `sensor`
has only a `generic` adapter, so a console board assigned it stops with `Error::Setup`, which
the run uses to check the failure log. `test/mini-bench.test.ts` checks the build. Results:
[board run](../../../docs/runtime.md#board-run-2026-12-03).
