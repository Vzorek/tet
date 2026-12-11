# Owner-local combat

[game.ts](game.ts) declares one player schema, instantiated per device. It does
not declare a health field for each participant. Only the test deployment has
a fixed four-device roster: root, A, B and C.

The game declares `corrections: "liveCorrections"`: the root sends an operation
(`storm`) down into a player's history and its merge actions write local fields,
both of which only that setting allows ([remote
reconciliation](../../../docs/state.md)).
Under the default, `"pausedCorrectionsOnly"`, the storm would be a timeline event and a reaction of
each player.

Root records and commits an environmental death in A's history while A is
partitioned. A can still fire using its local state. The fire records its target;
the receiving device records the attacker, damage and source event sequence.
Root waits for the referenced fire history before admitting the received hit.
Reconciliation preserves B's death and applies the environmental death to A.
Local admission then rejects further fire from A. C's history stays independent.

Its four-device Schwi regression (`bayou_owner_schwi_tests`: five schedules of
partitions, loss, duplication, reordering, background load and a reboot before hit
delivery) ran on the C++ tables of the deleted reference backend and went with it.
Only `root-mode.test.ts` builds the game.

See [full root](../../../docs/full-root.md#always).
