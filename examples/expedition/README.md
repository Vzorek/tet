# Expedition mechanics

`state.hpp` implements three independent game mechanics as a record of LVars:

| Mechanic | State | Contribution | Output threshold |
| --- | --- | --- | --- |
| Shared alarm | Grow-only flag | Raise alarm | Alarm is raised |
| Checkpoint gate | Maximum in [0, 5] | Advance to a reached checkpoint | At least checkpoint 3 |
| Team supply depot | Grow-only counter | Add to the originating collector's cumulative total | At least 6 deposits across collectors |

Extraction readiness combines the checkpoint and supply thresholds in rendering.
It is not a stored global field and needs no designated derivation device.
Each output reflects the rendering device's locally established facts.

The alarm remains raised for the game run. A maximum records the greatest
checkpoint reached: it does not prove that earlier checkpoints were visited.
Use a finite set and a contains-all threshold for that different mechanic.

The supply counter starts empty and allocates an entry when it first learns a
nonzero contribution from a collector. Entries use stable 64-bit writer identities,
not positions assigned in discovery order. No roster is required in the definition.
Each accepted local deposit prepares an absolute total for its writer; the executor must serialize prepare, durable
commit, and apply. Received contributions join with the local total by maximum.
Thus retries, relayed copies, and old contributions do not count as new deposits.
Thresholds refer to the sum of distinct writers' totals. Sparse entries are kept
in identity order in a vector. An existing writer's increment does not allocate;
a new writer can grow the vector. Merge stages the union before replacing state.
Allocation failures propagate to the caller without evicting entries or partially
merging. The future executor must handle memory exhaustion and pending work.

This does not deduplicate repeated physical input events or two devices claiming
the same physical item. Those require stable event/item identities. Reboot
recovery must restore writer totals and replay concrete logged contributions,
not re-execute add operations. Writer identity cannot be reassigned to another
concurrent writer. There is no automatic failover or counter reset.

The C++ counter checks each writer against its configured limit and rejects
per-writer overflow without mutation. Because the writer set can expand, the
mathematical sum can exceed uint64_t. Threshold evaluation subtracts each
contribution from the remaining threshold instead of calculating that sum.
JavaScript bindings must validate safe integers for amounts, writer totals,
and thresholds, and preserve writer identities without numeric precision loss.
Storage and field identities must be validated against the deployment before
accepting replicated data. These bindings and persistence are provided by the
production Tet runtime.

Authoring sketches live in `tet/design/lvars/expedition`: environmental state plus
separate class entry points for the alarm station, checkpoint station, collectors,
and output board. They are bundled with the example device adapters and executed in
native reference tests. The old Jaculus execution fixture has been removed.

Run `mechanics_schwi_tests` through the host CMake project in `tet/test` to exercise
the C++ mechanics through real Disnet Flood routing and simulated radio.

The removed `runtime_schwi_tests` formerly covered TypeScript, Jaculus, Chronicler and
replication path. See `tet/README.md`.
