# Chords: hardware events with parameters

A player class and a full root. A chord is a hardware event with a parameter, `buttons`, the mask of the buttons
pressed together. The `chord` handler passes it on into the input of the event `chord`, which sets the player's
`buttons`; the `strum` handler passes nothing on, so its event records none of it. Both add to the game's `plays`.
`player-logic.ts` is the same on a Logic board, typed by its events (`defineAdapter<typeof player, "logic">`).
`event_parameters_schwi_tests` plays it over Schwi. See [buttons](../../../docs/screens.md#buttons).
`tet test` and `tet studio` open this folder on its own: the Logic adapter draws with `logic-screen.ts`, a copy of the
board's screen helper from `devices/logic/` ([Logic boards](../../../docs/screens.md#the-logic-boards)).
`scenario.json` strums twice on a `generic` player and once on a Logic board's (`right_enter_clicked`); `expectations.json`
checks the plays. A scenario's input takes no parameters, so it plays no `chord`.
