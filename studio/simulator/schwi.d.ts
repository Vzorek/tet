/** Schwi's objective movement (schwi/include/bricks/schwi/movement.hpp), for `players.ts`. */

export interface MovementRange { min: number; max: number }

/** Relative weights of where to go next, by objective. None or all 0: wait where you are. */
export type ObjectiveTransitions = Record<string, number>;

export interface MovementObjective {
  /** The name of a device in scenario.json, or a place on the map in metres. */
  position: string | { x: number; y: number };
  /** How long to stay there. */
  dwellSeconds: MovementRange;
  /** Where to go next; anywhere else if left out. */
  transitions?: ObjectiveTransitions;
}

/** What a simulated player knows and can do: what their own device shows, and what they saw others show. */
export interface Player {
  readonly name: string;
  /** Their device's state, by the game's names, such as `charge`. */
  readonly state: Readonly<Record<string, number>>;
  /** What their device's screen shows. */
  readonly shown: string;
  /** Seconds since the game began. */
  readonly time: number;
  /** A number from 0 to 1, the same in every run with the same seed. */
  random(): number;
  /** Holds a button of their device until `release`, or until they leave. */
  hold(button: string): void;
  release(button: string): void;
  /** Presses a button of their device once. */
  press(button: string): void;
  /** The cards they may hold to a reader, by name: their own, then the loose ones, as scenario.json gives them. */
  readonly cards: readonly string[];
  /**
   * Holds a card to `station`, a device with a card reader at touch distance; without it, the nearest such device they
   * touch. One visit runs, with the card's `input` (none if left out, as on a real box); the card stays there until they walk away,
   * or hold it elsewhere. Holding it there again is one more visit. See docs/cards.md.
   */
  present(card: string, station?: string, input?: string): void;
  /**
   * What a device showed when they were last near it: its lights, as `{"leds":["#rrggbb",...]}` by group, if its render
   * lit any (`leds`, `status`, `display`), else its text; undefined if they were never near it.
   */
  saw(device: string): string | undefined;
}

export interface ObjectiveMovement {
  objectives: Record<string, MovementObjective>;
  /** How fast they walk, in metres a second, chosen anew for each way. */
  speed: MovementRange;
  /** Called when they have stayed long enough: where to next? Without it, the objective's `transitions`. */
  strategy?(player: Player, objective: string, transitions: ObjectiveTransitions): ObjectiveTransitions;
  /** Called when they come to an objective. */
  onObjectiveReached?(player: Player, objective: string): void;
}

/** The kinds of players, by the name that scenario.json's `player` gives. */
export type Players = Record<string, ObjectiveMovement>;
