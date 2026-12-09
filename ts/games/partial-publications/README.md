# Publications, ported to a game with a partial root

The partial-root counterpart of [`publications`](../publications/README.md). Games with a partial root have no
global scope, so the player's global `score` became a neighborhood field like `beacon`, and
its global `trophies` an LVar (`environment.GCounter`) on the root class. The root's
`alarms` (a GCounter whose start value the session draws) and `siren` (a Flag) stay LVars.
The state carrier (`0xc0`) carries all of them instead of publications (`0xbc`). Its `echo`
event reads the largest beacon and score in reach, so players advertise both and hear each
other: the build advertises a neighborhood field only when a resident reads it.
`node_publication_schwi_tests` plays it under a partial root in the same cases as the full-root
package: a beacon heard in reach and forgotten out of it, LVars crossing three hops under
loss and reordering, and the same LVar values, start value included, on every device. See
[the state carrier](../../../docs/partial-root-games.md#the-state-carrier-neighborhood-and-lvars-on-one-frame).
