# Publications regression

A full package (its global fields make it one) with one field of every scope a device
shares: a player's `beacon` (neighborhood), `score` and `trophies` (global, a number and a
GCounter), and the root's environment `alarms` (a GCounter whose start value the session
draws) and `siren` (a Flag) that player devices contribute to. Global and environment values
are publications; the beacon travels on each player's advertisement, as under a partial
root, because the `echo` event reads the largest beacon in reach. `node_publication_schwi_tests` plays it under
a full root. Its partial-root port, [`partial-publications`](../partial-publications/README.md), plays the
same cases on the partial-root runtime. See [publications](../../../docs/publications.md).
