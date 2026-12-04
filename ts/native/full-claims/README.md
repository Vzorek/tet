# Full-root game with a root class

A referee root class and a player class, compiled as a full runtime package (ABI 1, the
referee as ABI 2 logic). A player's claim is a stable event that adds to the `claims`
LVar. The operator's `call` button is a root event that reads the LVar: once the players
have claimed three times in all, each call counts a round and notifies every board, and
each player's reaction counts the notice in its own history. A full game has no requests.
`full_root_schwi_tests` plays it over Schwi. See
[notifications in full-root games](../../../docs/mini-root-games.md#notifications-in-full-root-games).
