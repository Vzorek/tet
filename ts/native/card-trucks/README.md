# Card trucks

Trucks are guest classes on NFC cards that boxes host; a box runs a truck's events
against the state on its card and reports them in its own history
([guests](../../../docs/guests.md)).

It keeps `remoteReconciliation: "always"` because a game with a guest class needs it:
a card's visits reach the root as reports replayed whole in the host's history, which
nothing splits into final and tentative parts. Whether a visit's local part should be
final too is an open question ([remote reconciliation](../../../docs/neighborhood-interactions.md#remote-reconciliation)).
