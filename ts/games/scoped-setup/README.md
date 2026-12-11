# Scoped setup

One field of every scope, each with a setup source: the game's local `storm` and
global `discoveries`, the player's info read from the setup row and the bundle,
and a device adapter that bundles a helper module. `bayou_js_tests` (`scoped_setup`)
loads its build and checks that each device resolves its own row, the game's
values and its seeded draw.

It keeps `corrections: "liveCorrections"` because `bayou_js_tests` runs it on Bayou
histories. See [full root](../../../docs/full-root.md#always).
