# Publications regression

A full package (its global fields make it one) with one field of every published scope: a
player's `beacon` (neighborhood), `score` and `trophies` (global, a number and a GCounter),
and the root's environment `alarms` (a GCounter whose start value the session draws) and
`siren` (a Flag) that players contribute to. `node_publication_schwi_tests` plays it under
a full root. Its mini port, [`mini-publications`](../mini-publications/README.md), plays the
same cases on the mini runtime. See [publications](../../../docs/publications.md).
