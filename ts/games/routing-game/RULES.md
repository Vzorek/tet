# Routing game ("Build a Rocket"): the rules

The rules of the outdoor routing game, and nothing about how Tet runs them. How the port maps them, and where it
departs from them, is in the [README](README.md#mapping).

**Sources:** the original game's `routing-system` repository ([what is known of it](../../../devices/rg_box/audio/SOURCE.md)), `boxes/game_logic/src/game/routing_game.{hpp,cpp}`
(`handle_card_visit`, `handle_tick`, `get_active`, `is_victory`); the round, from
`boxes/game_logic/data/robotabor_26/default_v3.json` ("Robotabor_v3.1"), the newest one.

## Pieces

- **Routers** are boxes, labelled with letters `A`–`Z`.
- **Links** join pairs of routers. Every link works both ways. A router may have any number of links.
- **The network is fixed for the whole round.** No link goes up or down during a round.
- **Cargo** comes in nine colours: gray, blue, purple, pink, red, orange, yellow, green and brown.
- **Trucks** are cards the players carry between routers. Each truck has one fixed colour and carries only cargo of
  that colour. A white card carries nothing.

## Processes

- **Each router runs one process:**
  - **inputs:** colours with amounts, at most two, except the goal's: the Destination's process may take three;
  - **outputs:** at most one colour, with an amount;
  - **a duration** in seconds.
- **Roles** follow from the process:
  - a router whose process has no inputs is a **Source**;
  - one with no outputs is a **Destination**;
  - any other is a **Factory**.
- **Storage:** a router stores the colours its process takes and makes.
  - The round gives every colour a storage capacity (20 in the current round). The router displays it, but nothing
    enforces it.
- **Each second, a process steps:**
  - **Start:** if the process is idle and storage holds every input amount, it takes the inputs and starts. A Source
    has no inputs, so it starts again as soon as it is idle.
  - **Finish:** if the process is running and its duration has passed, it adds the outputs to storage and counts one
    completion. In the original, the start counts as the first second, so a process finishes `duration − 1` seconds
    after it started.
  - **Fixed duration:** a process cannot finish before its duration has passed.

## A truck visit

A player taps a truck on a router. Each visit is decided in this order:

1. **Outside the round** (before the start, or once the round time is over), the visit is refused and nothing
   changes.
2. **The truck's first visit** of the round starts it empty.
3. **Hops:** on every later visit, the previous router must be this router or a router linked to it.
   - Otherwise the truck **crashes**.
   - A crashed truck stays crashed for the rest of the round, and every later visit with it is refused.
4. **Duty:** if the truck carries cargo and arrives from a different router, it pays **one unit** of its cargo. That
   unit is lost. Tapping again at the same router pays no duty.
5. **Unload:** if the truck carries cargo and this router's process takes its colour as an input, the **whole load**
   goes into the router's storage. The visit ends.
6. **Load:** otherwise, if this router's process makes the truck's colour and storage holds some, the truck loads
   **as much as fits**, up to **6 units** in all.
   - It may top up a partial load.
   - The amount moved is the smaller of the free space and what is stored.
7. **Record:** the visit is written on the truck: where, when, how much was loaded or unloaded, and the duty paid.

A white card's visit is recorded and changes nothing else. White cards are left out of the game for now.

## Winning

- **The round is won when a Destination completes its process once.** In the current round, that is the rocket at
  `E`, which takes 2 brown, 6 red and 8 purple.
- **Every router learns of the win and shows it**, including routers far from the Destination.
- **If time runs out first,** the round is lost. Time runs out once the round duration has passed: 900 s in the
  current round.

## Parameters

Every number in these rules is a parameter of the round's setup: the organizer chooses it when preparing a round, and
it stays the same for the whole round. A value given here is the current round's. The truck capacity may instead be
fixed for the game as a whole.

| Parameter | Current round |
|---|---|
| truck capacity | 6 units |
| duty per hop | 1 unit |
| inputs per process | at most 2, the goal's at most 3 |
| round duration | 900 s |
| process durations and amounts | per process, see below |
| storage capacity per colour (shown only) | 20 |

## Displays

- **A Source** shows its outputs and its progress.
- **A Factory** shows its inputs and outputs, with storage against capacity and the amount per run, and its progress.
- **A Destination** shows each input's storage against the amount it needs.

## The current round (Robotabor_v3.1)

- **Routers:** 16 routers, `A`–`P`.
- **Links:** 32 links (the file lists each link in both directions, 64 entries), four per router.
- **Durations:** every process takes 8 s, except the rocket, which takes 2 s.

| Router(s) | Process |
|---|---|
| `D`, `M` | source of blue |
| `G`, `J` | source of yellow |
| `B`, `O` | source of green |
| `F`, `P` | blue → gray |
| `C`, `L` | green → orange |
| `A`, `N` | yellow → pink |
| `I` | gray + orange → red |
| `H` | orange + pink → purple |
| `K` | pink + gray → brown |
| `E` | **rocket:** 2 brown + 6 red + 8 purple, the Destination |

## Not part of these rules

- **Effect cards:** +1, −1, clear, and +1 to an input. The original still handles them; whether they stay is open.
- **Locator cards:** commented out in the original.
- **Display, audio, admin and service mode.**
