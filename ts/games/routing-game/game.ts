import { all, definePackage, DeviceClass, due, environment, event, global, local, neighbor, neighborhood, object, present,
  seconds, sequence, setup, transaction } from "../authoring.js";

/*
 * The routing game ("Build a Rocket") from the outdoor game, rules only (tet/docs/routing-game-rules.md): routers
 * run one process that turns input cargo into output cargo over time, and RFID cards (trucks) carry one colour of cargo
 * between linked routers. Source, Factory and Destination are not separate rules: as in the original `rg::get_active`, a
 * router without process inputs is a Source, one without outputs a Destination, any other a Factory. The round is won
 * when a Destination completes its process (`rg::is_victory`), and every router shows it. See tet/docs/routing-game.md
 * for the mapping and the gaps.
 *
 * A truck is a guest (tet/docs/guests.md): its colour, load, crash mark and visit log live on the card. The card decides
 * what a visit does: its onEnter at a router runs the whole visit, and the cargo it moves is one
 * transaction with the router, resolved whole within the visit.
 */
const letters = { values: {
  A: 0, B: 1, C: 2, D: 3, E: 4, F: 5, G: 6, H: 7, I: 8, J: 9, K: 10, L: 11, M: 12,
  N: 13, O: 14, P: 15, Q: 16, R: 17, S: 18, T: 19, U: 20, V: 21, W: 22, X: 23, Y: 24, Z: 25,
} };
// Card colours, and a router's: none for an input or output it does not have. A white card carries nothing: its 10 is
// no router's colour, so it never matches an input or output, nor none.
const colours = { values: {
  gray: 1, blue: 2, purple: 3, pink: 4, red: 5, orange: 6, yellow: 7, green: 8, brown: 9, white: 10,
} };
const slots = { values: {
  none: 0, gray: 1, blue: 2, purple: 3, pink: 4, red: 5, orange: 6, yellow: 7, green: 8, brown: 9,
} };

// The bound on storage and on what one visit moves: it only keeps the arithmetic bounded, as the original's storage
// capacity is shown, never enforced.
const most = 1000;

// The root's class: a game with a full root in the default mode needs its root to play one. Its one field is the win,
// an environment Flag that a Destination raises and every router hears, as the original's `GameWasWon` broadcast.
export const organizer = new DeviceClass("organizer", { state: object({ won: environment.Flag() }) }, { singleton: true });

export const router = new DeviceClass("router", {
  info: object({
    // The process: its duration in ms (the round's seconds × 1000), and the units of each input and of the output per run.
    duration: local.number({ min: 1000, max: 3_600_000 }, setup.fromBundle("duration")),
    in1Amount: local.number({ min: 0, max: most }, setup.fromBundle("in1Amount")),
    in2Amount: local.number({ min: 0, max: most }, setup.fromBundle("in2Amount")),
    in3Amount: local.number({ min: 0, max: most }, setup.fromBundle("in3Amount")),
    outAmount: local.number({ min: 0, max: most }, setup.fromBundle("outAmount")),
    // Storage capacity of each colour, which the router shows; the original never enforces it, and neither does the port.
    capacity: local.number({ min: 0, max: most }, setup.fromBundle("capacity")),
  }),
  state: object({
    // Router letter, its links as a bit per linked router (bit 0 for A; a link works both ways, so both routers list
    // it), and the process's colours: at most two inputs and one output, and a third input for the goal, a Destination,
    // only, which the invariants below check. A visiting truck reads them, so
    // they are neighborhood state that no rule writes; setup gives them. Only the truck, a guest, reads them, so the
    // build advertises none of them over the radio.
    id: neighborhood.number({ min: 0, max: 25 }, setup.fromBundle("router", letters)),
    links: neighborhood.number({ min: 0, max: 0x3ff_ffff }, setup.fromBundle("links")),
    in1: neighborhood.number({ min: 0, max: 9 }, setup.fromBundle("in1", slots)),
    in2: neighborhood.number({ min: 0, max: 9 }, setup.fromBundle("in2", slots)),
    in3: neighborhood.number({ min: 0, max: 9 }, setup.fromBundle("in3", slots)),
    out: neighborhood.number({ min: 0, max: 9 }, setup.fromBundle("out", slots)),
    // The round's duty of a hop, which a visiting truck reads. Every router's row must give the same value, which
    // nothing checks: a truck pays the duty of the router it arrives at.
    duty: neighborhood.number({ min: 0, max: 15 }, setup.fromBundle("duty")),
    // Storage of each input and of the output, which a visit's transaction fills or empties. The original's
    // per-material capacity is shown but never enforced; the range only keeps the arithmetic bounded.
    stock1: local.number({ min: 0, max: most }, 0),
    stock2: local.number({ min: 0, max: most }, 0),
    stock3: local.number({ min: 0, max: most }, 0),
    stockOut: local.number({ min: 0, max: most }, 0),
    // The process is running.
    busy: local.number({ min: 0, max: 1 }, 0),
    // Completed runs (`executions_complete`). A Destination with one completed run has won the round.
    completed: global.number({ min: 0, max: 100000 }, 0),
    // This router shows the win: its own Destination completed, or it heard the organizer's `won`.
    won: local.number({ min: 0, max: 1 }, 0),
  }),
});

const r = router;

// The setup's process shape, which a truck's guards cannot check: only the goal, a router without an output, takes a
// third input, and the goal takes at least its first. Checked by the root as game invariants.
r.invariant("only the goal takes a third input", state => state.in3 === 0 || state.out === 0);
r.invariant("the goal fills its first input", state => state.out > 0 || state.in1 > 0);
// A truck's visit matches one of a router's colours at most, so its onEnter guards exclude each other.
r.invariant("a router's colours differ", state =>
  (state.in1 === 0 || (state.in1 !== state.in2 && state.in1 !== state.in3 && state.in1 !== state.out)) &&
  (state.in2 === 0 || (state.in2 !== state.in3 && state.in2 !== state.out)) && (state.in3 === 0 || state.in3 !== state.out));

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
// the declared max of `load`, which
// caps what a visit loads.
export const truck = new DeviceClass("truck", {
  state: object({
    colour: local.number({ min: 1, max: 10 }, setup.fromBundle("colour", colours)),
    load: local.number({ min: 0, max: 6 }, 0),
    crashed: local.number({ min: 0, max: 1 }, 0),
    visits: local.ring(8, { max: 25 }),
  }),
}, { guest: { hosts: ["router"] } });

// The cargo of a visit, one transaction with the router: the whole load into the storage of the input that takes its
// colour, or as much as fits from the output's storage. Each moves as much as fits, at most `moved`, which then holds
// what moved: the load after the duty, or what the router stores and the truck has room for, up to its capacity.
const cargo = { initiator: truck, responder: router, onPart: "loss", data: { moved: event.u32(0, most) } } as const;
export const unload1 = transaction("unload1", cargo);
unload1.moveUpTo(truck.state.load, router.state.stock1, unload1.data.moved);
export const unload2 = transaction("unload2", cargo);
unload2.moveUpTo(truck.state.load, router.state.stock2, unload2.data.moved);
export const unload3 = transaction("unload3", cargo);
unload3.moveUpTo(truck.state.load, router.state.stock3, unload3.data.moved);
export const load = transaction("load", cargo);
load.moveUpTo(router.state.stockOut, truck.state.load, load.data.moved);

/*
 * A visit, decided by the truck in the rules' order: its onEnter at the router runs the one of these whose guard holds
 * (a paused run refuses the visit). The arrival: a first visit, a hop over a link, which pays the duty, or a tap again
 * at the same router; a hop over no link crashes the truck. A crashed truck, or a white card off the links, matches
 * none, and the visit is refused. Then the cargo: unload where the router takes the truck's colour, load where it makes
 * it, else nothing. The host tries them in this order and runs the first that applies. Their guards exclude each
 * other: the arrivals do, and a truck's colour is at most one of a router's distinct colours (the invariant above).
 * Should a setup break that invariant, the order still keeps the rules' order: an unload (step 5) before the load.
 */
const t = truck.state;
const host = neighbor(router);
const h = host.state;
const last = t.visits.last();
const fresh = all(present(host), t.crashed.atMost(0));
const first = all(fresh, t.visits.size().atMost(0));
const hop = all(fresh, last.inBits(h.links), last.isNot(h.id));
const stay = all(fresh, last.is(h.id));
const logged = t.visits.append(h.id);
const paid = sequence(logged, t.load.subtractClamped(h.duty));
const idle = all(t.colour.isNot(h.in1), t.colour.isNot(h.in2), t.colour.isNot(h.in3), t.colour.isNot(h.out));
const give1 = unload1.start(host, { moved: t.load });
const give2 = unload2.start(host, { moved: t.load });
const give3 = unload3.start(host, { moved: t.load });
const take = load.start(host, { moved: most });

// A white card is never marked: as in the original, a white card off the links is refused at that visit only.
truck.onEnter("crash", host, all(fresh, t.colour.atMost(9), last.notInBits(h.links), last.isNot(h.id)),
  t.crashed.set(1));
// The first visit of the round starts the truck empty, as provisioning left it: it has nothing to unload.
truck.onEnter("firstLoad", host, all(first, t.colour.is(h.out)), sequence(logged, take));
truck.onEnter("first", host, all(first, t.colour.isNot(h.out)), logged);
truck.onEnter("hopUnload1", host, all(hop, t.colour.is(h.in1)), sequence(paid, give1));
truck.onEnter("hopUnload2", host, all(hop, t.colour.is(h.in2)), sequence(paid, give2));
truck.onEnter("hopUnload3", host, all(hop, t.colour.is(h.in3)), sequence(paid, give3));
truck.onEnter("hopLoad", host, all(hop, t.colour.is(h.out)), sequence(paid, take));
truck.onEnter("hop", host, all(hop, idle), paid);
truck.onEnter("stayUnload1", host, all(stay, t.colour.is(h.in1)), sequence(logged, give1));
truck.onEnter("stayUnload2", host, all(stay, t.colour.is(h.in2)), sequence(logged, give2));
truck.onEnter("stayUnload3", host, all(stay, t.colour.is(h.in3)), sequence(logged, give3));
truck.onEnter("stayLoad", host, all(stay, t.colour.is(h.out)), sequence(logged, take));
truck.onEnter("stay", host, all(stay, idle), logged);

// The round ends when the root pauses the run.
export default definePackage({
  root: "full",
  allowPause: true,
  pausedEvents: "discard",
  classes: [organizer, router, truck],
  adapters: {
    organizer: { generic: "./organizer-generic.ts" },
    // An rg_box router hosts trucks too: a host loads its guests' adapters for its own device type.
    router: { generic: "./router-generic.ts", rg_box: "./router-rg-box.ts" },
    truck: { generic: "./truck-generic.ts", rg_box: "./truck-generic.ts" },
  },
});
