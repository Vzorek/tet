import { all, definePackage, DeviceClass, event, global, local, neighbor, neighborhood, object, present, sequence, setup }
  from "../authoring.js";

/*
 * The routing game ("Build a Rocket") from the outdoor game, rules only: routers run one process that turns
 * input cargo into output cargo over time, and RFID cards (trucks) carry one colour of cargo between linked routers.
 * Source, Factory and Destination are not separate rules: as in the original `rg::get_active`, a router without
 * process inputs is a Source, one without outputs a Destination, any other a Factory. The round is won when a
 * Destination completes its process (`rg::is_victory`). See tet/docs/routing-game.md for the full mapping and gaps.
 *
 * A truck is a guest (tet/docs/guests.md): its colour, load, crash mark and visit log live on the card, and a router
 * runs its events during a visit. The router owns the visit: its `onLeave` takes what the truck's event handed over.
 */
const letters = { values: {
  A: 0, B: 1, C: 2, D: 3, E: 4, F: 5, G: 6, H: 7, I: 8, J: 9, K: 10, L: 11, M: 12,
  N: 13, O: 14, P: 15, Q: 16, R: 17, S: 18, T: 19, U: 20, V: 21, W: 22, X: 23, Y: 24, Z: 25,
} };
// Cargo colours, and a router's: none for an input or output it does not have.
const colours = { values: { gray: 1, blue: 2, purple: 3, pink: 4, red: 5, orange: 6, yellow: 7, green: 8 } };
const slots = { values: { none: 0, gray: 1, blue: 2, purple: 3, pink: 4, red: 5, orange: 6, yellow: 7, green: 8 } };

export const router = new DeviceClass("router", {
  info: object({
    // The process: the units of each input and of the output per run, and its duration in seconds.
    duration: local.number({ min: 1, max: 3600 }, setup.fromBundle("duration")),
    in1Amount: local.number({ min: 0, max: 10 }, setup.fromBundle("in1Amount")),
    in2Amount: local.number({ min: 0, max: 10 }, setup.fromBundle("in2Amount")),
    outAmount: local.number({ min: 0, max: 10 }, setup.fromBundle("outAmount")),
  }),
  state: object({
    // Router letter, up to two linked routers by number (A = 0; its own for none),
    // and the process's colours: at most two inputs and one output. A visiting truck reads them, so they are
    // neighborhood state that no rule writes; setup gives them. Link labels would pass the setup's 128.
    id: neighborhood.number({ min: 0, max: 25 }, setup.fromBundle("router", letters)),
    link1: neighborhood.number({ min: 0, max: 25 }, setup.fromBundle("link1")),
    link2: neighborhood.number({ min: 0, max: 25 }, setup.fromBundle("link2")),
    in1: neighborhood.number({ min: 0, max: 8 }, setup.fromBundle("in1", slots)),
    in2: neighborhood.number({ min: 0, max: 8 }, setup.fromBundle("in2", slots)),
    out: neighborhood.number({ min: 0, max: 8 }, setup.fromBundle("out", slots)),
    // Storage of each input and of the output. The original's per-material capacity is shown but never enforced; the
    // range only keeps the u32 arithmetic bounded. A truck reads the output's, to load from it.
    stock1: global.number({ min: 0, max: 1000 }, 0),
    stock2: global.number({ min: 0, max: 1000 }, 0),
    stockOut: neighborhood.number({ min: 0, max: 1000 }, 0),
    // The process is idle or busy (exactly one is 1): a guard can only test "at least", so each state has a field.
    idle: local.number({ min: 0, max: 1 }, 1),
    busy: local.number({ min: 0, max: 1 }, 0),
    // Game second at which the running process started, as the device adapter read it; display and restart only.
    startedAt: local.number({ min: 0, max: 86400 }, 0),
    // Completed runs (`executions_complete`). A Destination with one completed run has won the round.
    completed: global.number({ min: 0, max: 100000 }, 0),
  }),
});

const r = router;

// The process starts when it is idle and storage holds its inputs (`handle_tick`), consuming them. A Source has no
// inputs, so only `idle` guards it. A start whose inputs a reordered event took away never ran: nothing is consumed.
// GAP (since / periodic flows): the duration is not a rule; the device adapter's tick submits `finish` once
// `duration` seconds have passed by its game time.
const start = event.capture({ at: event.u32(0, 86400) });
r.registerEvent("start", start,
  all(r.state.idle.atLeast(1), r.state.stock1.atLeast(r.info.in1Amount), r.state.stock2.atLeast(r.info.in2Amount)),
  sequence(r.state.idle.subtract(1), r.state.busy.add(1), r.state.startedAt.set(start.at),
    r.state.stock1.subtract(r.info.in1Amount), r.state.stock2.subtract(r.info.in2Amount)),
  sequence());
r.registerEvent("finish", r.state.busy.atLeast(1), sequence(r.state.busy.subtract(1), r.state.idle.add(1),
  r.state.completed.add(1), r.state.stockOut.add(r.info.outAmount)), sequence());

// A truck card: one colour (its setup row's), at most six units, a crash mark, and its last eight routers. `gave1`,
// `gave2` and `took` are what its last event handed to or took from the router, which the router's onLeave settles.
export const truck = new DeviceClass("truck", {
  state: object({
    colour: local.number({ min: 1, max: 8 }, setup.fromBundle("colour", colours)),
    load: local.number({ min: 0, max: 6 }, 0),
    crashed: local.number({ min: 0, max: 1 }, 0),
    visits: local.ring(8, { max: 25 }),
    gave1: neighborhood.number({ min: 0, max: 6 }, 0),
    gave2: neighborhood.number({ min: 0, max: 6 }, 0),
    took: neighborhood.number({ min: 0, max: 1 }, 0),
  }),
}, { guest: { hosts: ["router"] } });

// A tap: the reader tries the arrivals in turn until one applies, then the unloads, then loads one unit at a time
// while that applies (`truck-generic.ts`). Every event sets what it hands over, so no onLeave settles a handover
// twice. A hop costs one unit of duty, a return to the same router too.
const t = truck.state;
const host = neighbor(router);
const fresh = all(present(host), t.crashed.atMost(0));
const handedNothing = sequence(t.gave1.set(0), t.gave2.set(0), t.took.set(0));
const logged = sequence(handedNothing, t.visits.append(host.state.id));
const taxed = sequence(logged, t.load.subtractClamped(1));
truck.registerEvent("first", host, all(fresh, t.visits.size().atMost(0)), logged);
truck.registerEvent("hop1", host,
  all(fresh, t.visits.last().atLeast(host.state.link1), t.visits.last().atMost(host.state.link1)), taxed);
truck.registerEvent("hop2", host,
  all(fresh, t.visits.last().atLeast(host.state.link2), t.visits.last().atMost(host.state.link2)), taxed);
// GAP (topology): no rule tests "none of the links", so the reader tries `crash` only once every arrival is refused.
truck.registerEvent("crash", host, all(fresh, t.visits.size().atLeast(1)), sequence(handedNothing, t.crashed.set(1)));
// Cargo this router consumes is unloaded whole.
truck.registerEvent("unload1", host, all(fresh, t.colour.atLeast(host.state.in1), t.colour.atMost(host.state.in1),
  t.load.atLeast(1)), sequence(t.gave1.set(t.load), t.gave2.set(0), t.took.set(0), t.load.set(0)));
truck.registerEvent("unload2", host, all(fresh, t.colour.atLeast(host.state.in2), t.colour.atMost(host.state.in2),
  t.load.atLeast(1)), sequence(t.gave1.set(0), t.gave2.set(t.load), t.took.set(0), t.load.set(0)));
// A router producing the colour loads one unit from its output, up to the card's six.
truck.registerEvent("load", host, all(fresh, t.colour.atLeast(host.state.out), t.colour.atMost(host.state.out),
  t.load.atMost(5), host.state.stockOut.atLeast(1)), sequence(t.gave1.set(0), t.gave2.set(0), t.took.set(1), t.load.add(1)));

// The router owns the visit: as the truck leaves, it takes the cargo handed over and gives the unit loaded.
const guest = neighbor(truck);
r.onLeave("dock", guest, r.state.stockOut.atLeast(guest.state.took), sequence(r.state.stock1.add(guest.state.gave1),
  r.state.stock2.add(guest.state.gave2), r.state.stockOut.subtract(guest.state.took)));

// The round ends when the root pauses the run; a visit a device made after that, unaware, does not count.
export default definePackage({
  root: "full",
  allowPause: true,
  pausedEvents: "discard",
  // Visits after the round's end are skipped whole, as the original game refuses them: the root reconciles them.
  remoteReconciliation: "always",
  classes: [router, truck],
  adapters: { router: { generic: "./router-generic.ts" }, truck: { generic: "./truck-generic.ts" } },
});
