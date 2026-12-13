# GhostBuster

Players carry packs and charge artefacts with their beams, while ghosts drain them. The players win when every
artefact is green at the same time.

The game keeps no win. An organizer placed to see every artefact judges it. The game has no values of the game and the
root decides nothing, so it needs only a partial root (`root: "partial"`) and plays the same under a full one.

The rules are in `game.ts`. Every piece plays on a semaphore, its `*-semaphore.ts` adapter ([below](#on-semaphores));
the `*-generic.ts` adapters are for host tests. Studio's example plays this folder on semaphores, with the simulated
players of `players.ts` in `scenario.json` ([the tutorial](../../../docs/tutorial.md#examples)); `tet test` plays the
scenario's `actions` instead: the organizer's gestures on two artefacts, and a pack carried to a charger, which
`expectations.json` checks.

## Pieces

| Device | Carried or placed | What it does |
|---|---|---|
| **Pack** | carried by a player | holds charge; its button fires the beam |
| **Ghost** | carried by a ghost player | its button makes it angry |
| **Charger** | placed | refills packs at touch |
| **Artefact** | placed | charged by beams, drained by angry ghosts, fades over time |

**Distances:** a rule acts only when the two devices are close enough: beams and chargers at `touch`, angry ghosts at
`near`, for packs and for artefacts alike. The radio's thresholds are tet's defaults, −50 and −70 dBm
([distance](../../../docs/rules.md#distance)).

**Timing:** each rule is a tick of one second that applies two steps. Every pack, ghost and charger in range counts:
two beams on one artefact charge it twice as fast.

## The goal

Every artefact at or above its goal, 90 % of its capacity, at the same time. A single beam cannot outpace an artefact's
fade, so the players must beam together.

## Pack

- **Charge:** from 0 up to the pack's capacity.
- **Firing:** while its button is held and it has charge, it fires the beam (`beam`, which neighbors hear) and loses
  the active drain each step.
- **Idle:** otherwise it loses the idle drain each step.
- **Charger:** at touch, a charger fills it to capacity.
- **Angry ghost:** each one near takes the pack's `haunted` each step.
- **Floor:** charge never goes below 0, and the beam stops when the charge is spent or the button released.
- **Screen:** `charge=… beam=…`.

## Ghost

- **Angry:** while its button is held (`angry`, which neighbors hear). Otherwise calm.
- **Nothing affects it.** A beam repels a ghost only by the players' rule: no device changes a ghost.
- **Screen:** `angry=…`.

## Charger

- **Refills** packs at touch. It has no state and no buttons.
- **Screen:** `charger`.

## Artefact

- **Charge:** from 0 up to the artefact's capacity.
- **Fade:** each step it loses its fade (`drainRate`), down to 0.
- **Beam:** each beam at touch adds its charge rate (`chargeRate`), up to capacity.
- **Angry ghost:** each one near takes the artefact's `haunted` each step, down to 0.
- **Screen:** the whole panel green at or above the goal, else red; then the charge, the rates and the beams in reach.
- **Buttons, for the organizer:** left and right lower and raise the charge rate, up and down raise and lower the fade,
  enter empties the artefact.

## Parameters

Every number is a parameter. The organizer changes the runtime ones during the game, on the admin page; the setup
gives each artefact its rates.

| Parameter | Kind | Default |
|---|---|---|
| `pack.capacity` | runtime | 360 |
| `pack.drain`, `pack.fireDrain` | runtime | 1, 5 a step |
| `pack.haunted` | runtime | 40 a step |
| `artefact.capacity` | runtime | 10,000 |
| `artefact.goal` | runtime | 90 % of capacity |
| `artefact.haunted` | runtime | 100 a step |
| `chargeRate`, `drainRate` of an artefact | setup, then its buttons | none |

## On semaphores

A semaphore ([devices](../../../docs/devices.md#semaphore)) has two buttons, SW1 and SW2, with their gestures, and 12
LEDs, which the adapters light as the original firmware lit the same board's, with the semaphore's screen helper
([screens](../../../docs/screens.md#the-semaphore), copied here as `semaphore-screen.ts`). A bar is a charge of its
capacity in twelfths: LED `i` is lit while the charge is over `i` twelfths. Each piece is one:

| Piece | Buttons | LEDs |
|---|---|---|
| **Pack** | SW1 held fires the beam (its reading `sw1`) | its charge as a bar: red, yellow-green (`#4b6432`) while the beam fires |
| **Ghost** | SW1 held makes it angry | blue; every other one dark while it is calm |
| **Charger** | none | green |
| **Artefact** | SW1: a click raises the charge rate, a double click lowers it. SW2: a click raises the fade, a double click lowers it. Both clicked at once (`chord`) empties it | its charge as a bar, green at or above the goal, else red |

The colours of the pack, the ghost and the charger are the original firmware's; the artefact's green and red are the
panel's of the rules above. The rates and the beams in reach, which the artefact's screen of the rules also shows, are
not on its LEDs. Studio's simulated players read the LEDs as a player would (`players.ts`): a hunter takes an artefact
whose bar is green as done, and a ghost stays calm while it sees a pack fire.

**Decisions to revisit:**

- **One button for the beam and the anger.** The rules give a pack and a ghost one button each, so SW1 is it and SW2
  does nothing. Either button could do it instead.
- **The organizer's five buttons on two.** The rules' left and right become SW1's double click and click, up and down
  SW2's click and double click, and enter the chord, which is harder to press by mistake than a click.
- **The artefact's panel as a bar.** The original artefact filled its panel green or red and drew the charge as a
  separate white bar. Twelve LEDs have no room for both, so the bar itself is green or red, which leaves an empty
  artefact dark.
- **The ghost's anger.** The original ghost was blue whatever it did. Here a calm ghost lights every other LED, so that
  its own state shows; the pattern has no source in the rules or the original.
