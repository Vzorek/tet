# Last shot: partitioned combat regression game

This older fixture tests a shared application history. For the per-device schema
and independently addressed owner histories, use [owner combat](../owner-combat/README.md).

[game.ts](game.ts) is a real game definition compiled by the normal native game
builder. All state, input handling, replication, reconciliation and presentation
run in C++. The permanent regression is
[bayou_combat_schwi_tests.cpp](../../../test/bayou_combat_schwi_tests.cpp), using
four Schwi devices: root, A, B and a spectator.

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

| Stage | Root's knowledge | A and B's local gameplay |
| --- | --- | --- |
| Partition | Root and spectator cannot reach A or B | A and B can reach each other |
| Environmental event, 10 ms | A loses 100 HP | Both still see A alive |
| Commitment, 35 ms | A's environmental death is committed | Environmental event still unknown |
| Attack, 60 ms | Root has not heard the attack | A kills B; B sees its own death |
| Reconnection | Root retains the attack through reconciliation | B stays dead; A learns its environmental death |
| Catch-up | Both players have canonical health zero | A's displayed HP falls 100 → 75 → 50 → 25 → 0 |
| Final commitment and restart | Environment first, attack second | Both deaths recover from the local journal |

The catch-up takes one second, in 25-HP steps every 250 ms from A's discovery of
the event. It is local presentation, not delayed authorization: A cannot attack
again as soon as its canonical health is zero. Animation ticks generate no
operations, writes or network messages. Reboot displays recovered canonical
health immediately; animation progress itself is not journaled.

The game-facing C++ input handler checks actor identity and `game.check(view,
code)` before `Replica::submit`. This is essential: the replica's dependency
check chooses between execution and reconciliation; it is not an input rejection
API. Already accepted operations enter through `receive` and remain eligible for
reconciliation. The fixture assumes trusted devices and assigned local actors;
it does not implement adversarial authentication.

The native analyzer correctly warns that `aAlive` and `bAlive` are retractable.
This game requests no permanent contribution or stable authorization. Preserving
B's death is an explicit application reconciliation rule covered by these
regressions, not a claim that the current analyzer has proved it for arbitrary
games. The committed environmental prefix is never rewritten. In the late case,
the committed order is not a claim about global chronological order.

## Running and maintaining the regression

```sh
npm run build --prefix tet/ts
npm test --prefix tet/ts
cmake -S tet/test -B /tmp/tet-combat-tests -DTET_BUILD_RUNTIME_TESTS=OFF
cmake --build /tmp/tet-combat-tests -j4
ctest --test-dir /tmp/tet-combat-tests --output-on-failure
```

`npm run build:combat --prefix tet/ts` rebuilds this package alone after the
compiler has been compiled. The normal npm build generates both example games.
The compiler regression builds this source through the public authoring API and
checks numeric output and the expected instability diagnostics. CMake generates
the native header and registers `bayou_combat_schwi_tests` in normal CTest runs;
no checked-in generated header can mask an incompatible API change.

Seven deterministic scenarios cover both ordinary attack directions, an
environmental-only control with a live victim, and four environmental conflicts.
The control verifies that a dead attacker with a still-healthy display cannot
attack a live player. The conflicts vary logical timestamps, radio latency,
device polling order, packet loss and duplicate delivery. They check normal
precondition-failure reconciliation and late-arrival reconciliation, every
observed intermediate state for B's resurrection, the exact catch-up tick
boundaries, forbidden post-discovery attacks, unchanged operation identity and
committed prefix, offline recovery before reconnecting, and final checkpoint
recovery on all four devices with radio disabled.

The fixture runs the production native interpreter, replica, binary codec,
anti-entropy scheduler, Disnet Flood and Chronicler over Schwi radio and simulated
NOR flash. It asserts single-datagram bounds and a fixed native-object budget
below 60 KiB. It does not measure a hardware Wi-Fi heap or total firmware RAM.
The four physical-board resource-game test is a separate fixture.
