# Scoped setup

One field of every scope, each with a setup source: the root's global `storm` and
environment `discoveries`, the player's info read from the setup row and the bundle,
and a device adapter that bundles a helper module. `bayou_scoped_setup_tests` replays
it through the native reference backend's generated C++ tables, and the runtime tests
load its runtime build.

It keeps `remoteReconciliation: "always"` because the native reference backend, which
replays each event whole, builds only `"always"` packages: its generated application
has no final and tentative parts, no commit verdict and no judge on the root. See
[remote reconciliation](../../../docs/neighborhood-interactions.md#remote-reconciliation).
