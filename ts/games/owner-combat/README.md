# Owner-local combat

[game.ts](game.ts) declares one player schema, instantiated per device. It does
not declare a health field for each participant. Only the test deployment has
a fixed four-device roster: root, A, B and C.

A player's storm, fire and hit change only its own state. The fire records its
target; the receiving device records the attacker, damage and source event
sequence.

A heal takes a medkit, a value of the game, and adds health. The game declares
`corrections: "liveCorrections"`: when two players out of each other's reach
take the last medkit, the root keeps the first heal and applies the later one's
merge by itself. The merge takes the health back: the root sends it to that
player as a correction ([live corrections](../../../docs/full-root.md#live-corrections)).
Under the default, `"pausedCorrectionsOnly"`, a merge changes values of the game
only, so the second player would keep its health.

Only `root-mode.test.ts` builds the game.
