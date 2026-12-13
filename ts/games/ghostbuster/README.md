# GhostBuster

Players carry packs and charge artefacts with their beams, while ghosts drain them. The players win when every
artefact is green at the same time.

The game keeps no win. An organizer placed to see every artefact judges it. The game has no values of the game and the
root decides nothing, so it needs only a partial root (`root: "partial"`) and plays the same under a full one.

The rules are in `game.ts`, the screens in the `*-generic.ts` adapters. Studio's example plays it with simulated players
(`studio/examples/ghostbuster/`, [the tutorial](../../../docs/tutorial.md#examples)).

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
