# Scoped setup

One field of every scope, each with a setup source: the root's global `storm` and
environment `discoveries`, the player's info read from the setup row and the bundle,
and a device adapter that bundles a helper module. `bayou_js_tests` (`scoped_setup`)
loads its build and checks that each device resolves its own row, the shared
environment and its seeded draw.

It keeps `remoteReconciliation: "always"` because `bayou_js_tests` runs it on Bayou
histories, until stage 5 of the [commitment engine](../../../docs/commitment-engine.md#implementation-plan)
moves it to the default mode. See [remote
reconciliation](../../../docs/neighborhood-interactions.md#remote-reconciliation).
