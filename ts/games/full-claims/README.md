# Game with a full root and a root class

A referee root class and a player class, compiled as a full runtime package. A player's claim adds to the `claims`
value of the game. The organizer's `call` button is a root event that reads it: once the player devices
have claimed three times in all, each call counts a round and pushes a timeline event every device, and
each player's reaction counts the timeline event on its own state. A game with a full root has no requests.
`full_root_schwi_tests` plays it over Schwi. See
[timeline events in games with a full root](../../../docs/full-root.md).
