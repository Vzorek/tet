import { all, definePackage, DeviceClass, due, environment, global, local, neighbor, neighborhood, object, present, seconds,
  sequence, setup } from "../authoring.js";

/*
 * The routing game ("Build a Rocket") from the outdoor game, rules only (tet/docs/routing-game-rules.md): routers
 * run one process that turns input cargo into output cargo over time, and RFID cards (trucks) carry one colour of cargo
 * between linked routers. Source, Factory and Destination are not separate rules: as in the original `rg::get_active`, a
 * router without process inputs is a Source, one without outputs a Destination, any other a Factory. The round is won
 * when a Destination completes its process (`rg::is_victory`), and every router shows it. See tet/docs/routing-game.md
 * for the mapping and the gaps.
 *
 * A truck is a guest (tet/docs/guests.md): its colour, load, crash mark and visit log live on the card, and a router
 * runs its events during a visit. The router owns the visit: its `onEnter` takes what the truck's last event there handed
 * over.
 */
const letters = { values: {
  A: 0, B: 1, C: 2, D: 3, E: 4, F: 5, G: 6, H: 7, I: 8, J: 9, K: 10, L: 11, M: 12,
  N: 13, O: 14, P: 15, Q: 16, R: 17, S: 18, T: 19, U: 20, V: 21, W: 22, X: 23, Y: 24, Z: 25,
} };
// Card colours (white carries nothing), and a router's: none for an input or output it does not have.
const colours = { values: {
  white: 0, gray: 1, blue: 2, purple: 3, pink: 4, red: 5, orange: 6, yellow: 7, green: 8, brown: 9,
} };
const slots = { values: {
  none: 0, gray: 1, blue: 2, purple: 3, pink: 4, red: 5, orange: 6, yellow: 7, green: 8, brown: 9,
} };

// The root's class: a game with a full root in the default mode needs its root to play one. Its one field is the win,
// an environment Flag that a Destination raises and every router hears, as the original's `GameWasWon` broadcast.
export const organizer = new DeviceClass("organizer", { state: object({ won: environment.Flag() }) }, { singleton: true });

export const router = new DeviceClass("router", {
  info: object({
    // The process: its duration in ms (the round's seconds × 1000), and the units of each input and of the output per run.
    duration: local.number({ min: 1000, max: 3_600_000 }, setup.fromBundle("duration")),
    in1Amount: local.number({ min: 0, max: 1000 }, setup.fromBundle("in1Amount")),
    in2Amount: local.number({ min: 0, max: 1000 }, setup.fromBundle("in2Amount")),
    in3Amount: local.number({ min: 0, max: 1000 }, setup.fromBundle("in3Amount")),
    outAmount: local.number({ min: 0, max: 1000 }, setup.fromBundle("outAmount")),
    // Storage capacity of each colour, which the router shows; the original never enforces it, and neither does the port.
    capacity: local.number({ min: 0, max: 1000 }, setup.fromBundle("capacity")),
  }),
  state: object({
    // Router letter, its links as a bit per linked router (bit 0 for A; a link works both ways, so both routers list
    // it), and the process's colours: at most two inputs and one output, and a third input for the goal, a Destination,
    // only, which setup alone keeps: a guard cannot test a host's field for
    // "at most". A visiting truck reads them, so they are neighborhood state that no rule writes; setup gives them.
    id: neighborhood.number({ min: 0, max: 25 }, setup.fromBundle("router", letters)),
    links: neighborhood.number({ min: 0, max: 0x3ff_ffff }, setup.fromBundle("links")),
    in1: neighborhood.number({ min: 0, max: 9 }, setup.fromBundle("in1", slots)),
    in2: neighborhood.number({ min: 0, max: 9 }, setup.fromBundle("in2", slots)),
    in3: neighborhood.number({ min: 0, max: 9 }, setup.fromBundle("in3", slots)),
    out: neighborhood.number({ min: 0, max: 9 }, setup.fromBundle("out", slots)),
    // The round's duty of a hop, which a visiting truck reads. Every router's row must give the same value, which
    // nothing checks: a truck pays the duty of the router it arrives at.
    duty: neighborhood.number({ min: 0, max: 15 }, setup.fromBundle("duty")),
    // Storage of each input and of the output. The original's per-material capacity is shown but never enforced; the
    // range only keeps the arithmetic bounded. A truck reads the output's, to load from it.
    stock1: global.number({ min: 0, max: 1000 }, 0),
    stock2: global.number({ min: 0, max: 1000 }, 0),
    stock3: global.number({ min: 0, max: 1000 }, 0),
    stockOut: neighborhood.number({ min: 0, max: 1000 }, 0),
    // The process is running.
    busy: local.number({ min: 0, max: 1 }, 0),
    // Completed runs (`executions_complete`). A Destination with one completed run has won the round.
    completed: global.number({ min: 0, max: 100000 }, 0),
    // This router shows the win: its own Destination completed, or it heard the organizer's `won`.
    won: local.number({ min: 0, max: 1 }, 0),
  }),
});

const r = router;

// The process starts when it is not running and storage holds its inputs (`handle_tick`), consuming them; a Source has
// no inputs, so only `busy` guards it. It finishes `duration` after the game time its start recorded: `start` schedules
// `finish`, which the router then makes itself, and whose guard replay checks (tet/docs/game-time.md#scheduled-events).
r.registerEvent("start",
  all(r.state.busy.atMost(0), r.state.stock1.atLeast(r.info.in1Amount), r.state.stock2.atLeast(r.info.in2Amount),
    r.state.stock3.atLeast(r.info.in3Amount)),
  sequence(r.state.busy.set(1), r.state.stock1.subtract(r.info.in1Amount), r.state.stock2.subtract(r.info.in2Amount),
    r.state.stock3.subtract(r.info.in3Amount), r.schedule("finish", r.info.duration)));
r.registerEvent("finish", all(due(), r.state.busy.atLeast(1)), sequence(r.state.busy.set(0), r.state.completed.add(1),
  r.state.stockOut.add(r.info.outAmount)));

// The win, after one completion of a Destination (inputs, no output), as the rules word it: it raises the organizer's
// Flag, which spreads from neighbor to neighbor to every router, however far from the Destination or the root, and
// each router shows it. The ticks' one-second period is the port's polling of a flag, not a number of the rules.
const won = organizer.state.won;
r.tick("win", seconds(1),
  all(r.state.completed.atLeast(1), r.state.in1.atLeast(1), r.state.out.atMost(0), r.state.won.atMost(0)),
  sequence(r.state.won.set(1), won.raise()));
r.tick("hear", seconds(1), all(won.atLeast(1), r.state.won.atMost(0)), r.state.won.set(1));

// A truck card: one colour (its setup row's), a load, a crash mark, and its last eight routers. The truck capacity is
// the declared max of `load`, which caps every add;
// `took` has the same max. `gave1`–`gave3` and `took` are
// what its last event handed to or took from router `at`, which that router's next onEnter for it settles.
export const truck = new DeviceClass("truck", {
  state: object({
    colour: local.number({ min: 0, max: 9 }, setup.fromBundle("colour", colours)),
    load: local.number({ min: 0, max: 6 }, 0),
    crashed: local.number({ min: 0, max: 1 }, 0),
    visits: local.ring(8, { max: 25 }),
    gave1: neighborhood.number({ min: 0, max: 15 }, 0),
    gave2: neighborhood.number({ min: 0, max: 15 }, 0),
    gave3: neighborhood.number({ min: 0, max: 15 }, 0),
    took: neighborhood.number({ min: 0, max: 6 }, 0),
    at: neighborhood.number({ min: 0, max: 25 }, 0),
  }),
}, { guest: { hosts: ["router"] } });

// A tap: the reader runs the arrival that applies (exactly one of `first`, `hop`, `stay`, `crash` does), then an unload,
// and only if none applied, the load, then `settle` (`truck-generic.ts`). The router's onEnter in each visit settles
// what the visit before at this router handed over, so the arrival and `settle` clear the handover, and the one unload
// or load of a tap between them sets only what it hands over, and where.
const t = truck.state;
const host = neighbor(router);
const fresh = all(present(host), t.crashed.atMost(0));
const handedNothing = sequence(t.gave1.set(0), t.gave2.set(0), t.gave3.set(0), t.took.set(0));
const logged = sequence(handedNothing, t.visits.append(host.state.id));
const last = t.visits.last();
truck.registerEvent("first", host, all(fresh, t.visits.size().atMost(0)), logged);
// A hop over a link costs the round's duty; a tap again at the same router costs none, even if setup listed a router's
// own bit among its links.
truck.registerEvent("hop", host, all(fresh, last.inBits(host.state.links), last.isNot(host.state.id)),
  sequence(logged, t.load.subtractClamped(host.state.duty)));
truck.registerEvent("stay", host, all(fresh, last.is(host.state.id)), logged);
// A white card is never marked: as in the original, a white card off the links is refused at that tap only.
truck.registerEvent("crash", host,
  all(fresh, t.colour.atLeast(1), last.notInBits(host.state.links), last.isNot(host.state.id)),
  sequence(handedNothing, t.crashed.set(1)));
// Cargo this router consumes is unloaded whole.
truck.registerEvent("unload1", host,
  all(fresh, t.load.atLeast(1), t.colour.atLeast(host.state.in1), t.colour.atMost(host.state.in1)),
  sequence(t.gave1.set(t.load), t.at.set(host.state.id), t.load.set(0)));
truck.registerEvent("unload2", host,
  all(fresh, t.load.atLeast(1), t.colour.atLeast(host.state.in2), t.colour.atMost(host.state.in2)),
  sequence(t.gave2.set(t.load), t.at.set(host.state.id), t.load.set(0)));
truck.registerEvent("unload3", host,
  all(fresh, t.load.atLeast(1), t.colour.atLeast(host.state.in3), t.colour.atMost(host.state.in3)),
  sequence(t.gave3.set(t.load), t.at.set(host.state.id), t.load.set(0)));
// A router producing the colour loads as much as fits: `load` adds its stock, capped at the truck capacity, and `took`
// is what that added. Every operand reads the state before the event while writes compose in order, so `took` goes
// from the load to the capped sum and back down by the load. A full truck loads nothing (a guard has no "less than"),
// and the visit still commits.
truck.registerEvent("load", host, all(fresh, t.colour.atLeast(1), t.colour.atLeast(host.state.out),
  t.colour.atMost(host.state.out), host.state.stockOut.atLeast(1)),
  sequence(t.at.set(host.state.id), t.took.set(t.load), t.took.addClamped(host.state.stockOut), t.took.subtract(t.load),
    t.load.addClamped(host.state.stockOut)));
truck.registerEvent("settle", host, fresh, handedNothing);

// The router owns the visit: as the truck enters, it takes the cargo the truck handed it in the visit before and gives
// what that loaded. Its onLeave could not: it sees only the truck's id.
const guest = neighbor(truck);
r.onEnter("dock", guest,
  all(r.state.id.atLeast(guest.state.at), r.state.id.atMost(guest.state.at), r.state.stockOut.atLeast(guest.state.took)),
  sequence(r.state.stock1.add(guest.state.gave1), r.state.stock2.add(guest.state.gave2),
    r.state.stock3.add(guest.state.gave3), r.state.stockOut.subtract(guest.state.took)));

// The round ends when the root pauses the run.
export default definePackage({
  root: "full",
  allowPause: true,
  pausedEvents: "discard",
  classes: [organizer, router, truck],
  adapters: {
    organizer: { generic: "./organizer-generic.ts" },
    router: { generic: "./router-generic.ts" },
    truck: { generic: "./truck-generic.ts" },
  },
});
