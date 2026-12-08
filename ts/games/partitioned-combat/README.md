# Last shot: partitioned combat regression game

This older fixture tests a shared application history: a legacy `defineGame` game,
always on Bayou histories with a full root. For the per-device schema and
independently addressed owner histories, use [owner combat](../owner-combat/README.md).

[game.ts](game.ts) is a real game definition built by the normal game build into
runtime JS. `bayou_js_tests` (`combat`) runs it with the
[render fixture](../../../test/fixtures/bayou-render.js) as its device adapter, and
the Node suites (`bayou_node_tests`, `node_clock_schwi_tests`,
`node_relay_schwi_tests`, `node_loading_tests`) use it as their package with a full
root.

Each player starts with 100 HP. Either living player can kill the other with one
100-damage attack. The environment can deal 100 damage to A. The root receives
that external event at a simulated time; the external trigger itself is outside
the game test. There is no healing or respawn within this round.

An attack accepted by a player's device while that player appears alive still
lands, even when the device later learns the attacker was already dead. Both the
normal action and its reconciliation action damage the victim. Reconciliation
also increments `reconciledKills`, allowing the regression to distinguish it
from normal execution. Checked subtraction makes another lethal hit on an
already-dead victim an atomic no-op; this is not a general saturating-damage API.

The analyzer correctly warns that `aAlive` and `bAlive` are retractable
(`game-build.test.ts`). This game requests no permanent contribution or stable
authorization.

Its four-device Schwi regression of a partition (`bayou_combat_schwi_tests`, on the
C++ tables the deleted reference backend generated) went with that backend;
it tested Bayou replay and reconciliation only.
