# Game with a full root and a root class

A referee root class and a player class, compiled as a full runtime package (ABI 1, the
referee as ABI 2 logic). A player's claim is a stable event that adds to the `claims`
LVar. The organizer's `call` button is a root event that reads the LVar: once the player devices
have claimed three times in all, each call counts a round and pushes a timeline event every device, and
each player's reaction counts the timeline event in its own history. A game with a full root has no requests.
`full_root_schwi_tests` plays it over Schwi. See
[timeline events in games with a full root](../../../docs/partial-root-games.md#timeline-events-in-games-with-a-full-root).
