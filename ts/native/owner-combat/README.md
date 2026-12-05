# Owner-local combat

[game.ts](game.ts) declares one player schema, instantiated per device. It does
not declare a health field for each participant. Only the test deployment has
a fixed four-device roster: root, A, B and C.

The game declares `remoteReconciliation: "always"`: the root sends an operation
(`storm`) down into a player's history and its merge actions write local fields,
both of which only that setting allows. It keeps the root's whole-event replay
covered ([remote reconciliation](../../../docs/neighborhood-interactions.md#remote-reconciliation)).
Under the default, `"never"`, the storm would be a timeline event and a reaction of
each player.

Root records and commits an environmental death in A's history while A is
partitioned. A can still fire using its local state. The fire records its target;
the receiving device records the attacker, damage and source event sequence.
Root waits for the referenced fire history before admitting the received hit.
Reconciliation preserves B's death and applies the environmental death to A.
Local admission then rejects further fire from A. C's history stays independent.

The C++ test supplies the environment trigger, physical interaction adapter and
receipt validation. These are explicit integration hooks; the compiler does not
infer an interaction protocol from the names `fire` and `hit`. Target zero is a
practice shot in this fixture. Player IDs are u32 inputs, not TS per-player fields.

```sh
npm run build --prefix tet/ts
cmake -S tet/test -B /tmp/tet-owner -DTET_BUILD_RUNTIME_TESTS=OFF
cmake --build /tmp/tet-owner -j4
ctest --test-dir /tmp/tet-owner -V -R '^bayou_owner_schwi_tests$'
```

Five schedules cover normal and reversed polling, short and longer delays,
deterministic loss/duplication/reordering, saturated background offers and reboot
before hit delivery. Retained fire records reconstruct outgoing retries after
reboot; the receiver deduplicates them from its journal. Gameplay retry backoff
is 12–192 ms in this accelerated simulation, sharing the resident's send budget.
There is no delivery acknowledgment or automatic retirement of those retries.

The tested host configuration reports these core object sizes:

| Resource | Root, three owner histories | Player, one history |
| --- | ---: | ---: |
| Core objects and accounted scratch | 11,333 bytes | 3,845 bytes |
| Simulated Chronicler flash allocation | 73,728 bytes | 24,576 bytes |

The largest observed frame is 28 bytes including Disnet framing. Worst-case
generated event layouts are separately checked against a 192-byte frame budget.
Five runs sent 15–16 gameplay retries each; loss runs also offered more than 1,300
background frames. These tests are not physical-radio throughput measurements.
Object counts exclude OS/radio allocations and Chronicler dynamic buffers.

See [owner replication](../../../design/owner-replication.md) for capacity,
commitment, setup, publication and clock assumptions. Full journals backpressure;
[history compaction](../../../design/history-compaction.md) is available for
eligible committed records. This fixture keeps fire records pinned for its
outgoing retries; delivery-based retry retirement remains unsupported.
