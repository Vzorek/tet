import { all, any, definePackage, defineGameInfo, DeviceClass, due, environment, event, global, guards, local, match,
  neighborhood, object, setup, transaction } from "../authoring.js";

/*
 * The routing game ("Build a Rocket") from the outdoor game, rules only (tet/docs/routing-game-rules.md): routers
 * run one process that turns input cargo into output cargo over time, and RFID cards (trucks) carry one colour of cargo
 * between linked routers. A router is a source (an output only), a factory (up to two inputs and an output) or the
 * sink, the goal (up to three inputs, no output), each its own class.
 * The round is won when the sink completes its process once, and
 * every router shows it. See tet/docs/routing-game.md for the mapping and the gaps.
 *
 * A truck is a guest (tet/docs/guests.md): a card whose cargo's colour is the colour of the setup row that matched it,
 * a colour row matching the colour written on the card's persistent page;
 * a card matched by a UID or marking-only row has none, and its setup fails. Every card
 * plays the one `truck` class for now; white cards are left out.
 * One class per colour waits for class templates
 * (tet/docs/routing-game.md#trucks). Its load, crash and visit log live on the card. The card decides what a
 * visit does: its `enter` at a router runs the whole visit, and the cargo it moves is one transaction with the router,
 * resolved whole within the visit.
 */

// A router's letter is its persistent name (tet/docs/device-linking.md), which its setup row matches.
const letters = { values: { A: 0, B: 1, C: 2, D: 3, E: 4, F: 5, G: 6, H: 7, I: 8, J: 9, K: 10, L: 11, M: 12, N: 13, O: 14, P: 15, Q: 16, R: 17, S: 18, T: 19, U: 20, V: 21, W: 22, X: 23, Y: 24, Z: 25 } };
// A router's colours, and a card's. An input a router does not have is none.
const colours = { values: { gray: 1, blue: 2, purple: 3, pink: 4, red: 5, orange: 6, yellow: 7, green: 8, brown: 9 } };
const slots = { values: { none: 0, gray: 1, blue: 2, purple: 3, pink: 4, red: 5, orange: 6, yellow: 7, green: 8, brown: 9 } };

// The bound on storage and on what one visit moves: it only keeps the arithmetic bounded, as the original's storage
// capacity is shown, never enforced.
const most = 1000;

// The round's game-wide values: the duty of a hop, which every
// truck reads.
export const game = defineGameInfo(object({ duty: local.number({ min: 0, max: 15 }, setup.fromBundle("duty")) }));

// The root's class: a game with a full root in the default mode needs its root to play one. Its one field is the win,
// an environment Flag that the sink raises and every router reads, as the original's `GameWasWon` broadcast.
export const organizer = new DeviceClass("organizer", { state: object({ won: environment.Flag() }) }, { singleton: true });
const won = organizer.state.won;

// What every router has. Its letter, from its name, and its links, a bit per linked router (bit 0 for A; a link works
// both ways, so both routers list it), are neighborhood state that only a visiting truck reads, so the build advertises
// neither over the radio. Completed runs (`executions_complete`) only grow: an unbounded counter. It becomes
// `monotonic.counter({}, 0)` once the monotonic scope is built.
const id = neighborhood.number({ min: 0, max: 25 }, setup.fromIdentifier("letter", letters));
const links = neighborhood.number({ min: 0, max: 0x3ff_ffff }, setup.fromBundle("links"));
const busy = local.number({ min: 0, max: 1 }, 0);
const completed = global.GCounter(0);
// Crashes here, one per truck that crashed, which the box's crash cue reads: a visit's state shows the router only so.
const crashes = local.number({ min: 0, max: 65_535 }, 0);
// The process's duration in ms (the round's seconds × 1000), storage capacity of each colour, which the router shows
// and the original never enforces, and the units of each input and of the output per run.
const duration = local.number({ min: 1000, max: 3_600_000 }, setup.fromBundle("duration"));
const capacity = local.number({ min: 0, max: most }, setup.fromBundle("capacity"));
const stock = local.number({ min: 0, max: most }, 0);

export const source = new DeviceClass("source", {
  info: object({ duration, capacity, outAmount: local.number({ min: 0, max: most }, setup.fromBundle("outAmount")) }),
  state: object({ id, links, busy, completed, crashes, stockOut: stock,
    out: neighborhood.number({ min: 1, max: 9 }, setup.fromBundle("out", colours)) }),
});
export const factory = new DeviceClass("factory", {
  info: object({ duration, capacity, in1Amount: local.number({ min: 0, max: most }, setup.fromBundle("in1Amount")),
    in2Amount: local.number({ min: 0, max: most }, setup.fromBundle("in2Amount")),
    outAmount: local.number({ min: 0, max: most }, setup.fromBundle("outAmount")) }),
  state: object({ id, links, busy, completed, crashes, stock1: stock, stock2: stock, stockOut: stock,
    in1: neighborhood.number({ min: 1, max: 9 }, setup.fromBundle("in1", colours)),
    in2: neighborhood.number({ min: 0, max: 9 }, setup.fromBundle("in2", slots)),
    out: neighborhood.number({ min: 1, max: 9 }, setup.fromBundle("out", colours)) }),
});
// The goal.
export const sink = new DeviceClass("sink", {
  info: object({ duration, in1Amount: local.number({ min: 0, max: most }, setup.fromBundle("in1Amount")),
    in2Amount: local.number({ min: 0, max: most }, setup.fromBundle("in2Amount")),
    in3Amount: local.number({ min: 0, max: most }, setup.fromBundle("in3Amount")) }),
  state: object({ id, links, busy, completed, crashes, stock1: stock, stock2: stock, stock3: stock,
    in1: neighborhood.number({ min: 1, max: 9 }, setup.fromBundle("in1", colours)),
    in2: neighborhood.number({ min: 0, max: 9 }, setup.fromBundle("in2", slots)),
    in3: neighborhood.number({ min: 0, max: 9 }, setup.fromBundle("in3", slots)) }),
});

// The process starts when it is not running and storage holds its inputs (`handle_tick`), consuming them; a source has
// none, so only `busy` guards it. It finishes `duration` after the game time its start recorded: `start` schedules
// `finish`, which the router then makes itself, and whose guard replay checks (tet/docs/game-time.md#scheduled-events).
source.registerEvent("start", source.state.busy.atMost(0),
  [source.state.busy.set(1), source.schedule("finish", source.info.duration)]);
source.registerEvent("finish", all(due(), source.state.busy.atLeast(1)), [source.state.busy.set(0),
  source.state.completed.add(1), source.state.stockOut.add(source.info.outAmount)]);

const f = factory.state;
factory.registerEvent("start", all(f.busy.atMost(0), f.stock1.atLeast(factory.info.in1Amount),
  f.stock2.atLeast(factory.info.in2Amount)), [f.busy.set(1), f.stock1.subtract(factory.info.in1Amount),
  f.stock2.subtract(factory.info.in2Amount), factory.schedule("finish", factory.info.duration)]);
factory.registerEvent("finish", all(due(), f.busy.atLeast(1)), [f.busy.set(0), f.completed.add(1),
  f.stockOut.add(factory.info.outAmount)]);

// The sink's completion wins the round, as the rules word it: it raises the organizer's Flag, which spreads from
// neighbor to neighbor to every router, however far from the sink or the root, and each router shows it.
const s = sink.state;
sink.registerEvent("start", all(s.busy.atMost(0), s.stock1.atLeast(sink.info.in1Amount),
  s.stock2.atLeast(sink.info.in2Amount), s.stock3.atLeast(sink.info.in3Amount)), [s.busy.set(1),
  s.stock1.subtract(sink.info.in1Amount), s.stock2.subtract(sink.info.in2Amount), s.stock3.subtract(sink.info.in3Amount),
  sink.schedule("finish", sink.info.duration)]);
sink.registerEvent("finish", all(due(), s.busy.atLeast(1)), [s.busy.set(0), s.completed.add(1), won.raise()]);

/*
 * A truck: its colour, the one its setup row matched the card by (not read from the card itself), a load, whether it is intact and its last eight routers. The
 * truck capacity is the declared max of
 * `load`, which caps what a visit loads.
 */
export const truck = new DeviceClass("truck", {
  info: object({ colour: local.number({ min: 1, max: 9 }, setup.fromIdentifier("colour", colours)) }),
  state: object({
    load: local.number({ min: 0, max: 6 }, 0),
    intact: local.number({ min: 0, max: 1 }, 1),
    visits: local.ring(8, { max: 25 }),
  }),
}, { guest: { hosts: ["source", "factory", "sink"] } });

// The cargo of a visit, one transaction with the router: the whole load into the storage of the input that takes its
// colour, or as much as fits from the output's storage. Each moves as much as fits, at most `moved`, which then holds
// what moved: the load after the duty, or what the router stores and the truck has room for, up to its capacity.
const data = { moved: event.u32(0, most) };
export const loadSource = transaction("loadSource", { initiator: truck, responder: source, onPart: "loss", data });
loadSource.moveUpTo(source.state.stockOut, truck.state.load, loadSource.data.moved);
export const unload1Factory = transaction("unload1Factory", { initiator: truck, responder: factory, onPart: "loss", data });
unload1Factory.moveUpTo(truck.state.load, factory.state.stock1, unload1Factory.data.moved);
export const unload2Factory = transaction("unload2Factory", { initiator: truck, responder: factory, onPart: "loss", data });
unload2Factory.moveUpTo(truck.state.load, factory.state.stock2, unload2Factory.data.moved);
export const loadFactory = transaction("loadFactory", { initiator: truck, responder: factory, onPart: "loss", data });
loadFactory.moveUpTo(factory.state.stockOut, truck.state.load, loadFactory.data.moved);
export const unload1Sink = transaction("unload1Sink", { initiator: truck, responder: sink, onPart: "loss", data });
unload1Sink.moveUpTo(truck.state.load, sink.state.stock1, unload1Sink.data.moved);
export const unload2Sink = transaction("unload2Sink", { initiator: truck, responder: sink, onPart: "loss", data });
unload2Sink.moveUpTo(truck.state.load, sink.state.stock2, unload2Sink.data.moved);
export const unload3Sink = transaction("unload3Sink", { initiator: truck, responder: sink, onPart: "loss", data });
unload3Sink.moveUpTo(truck.state.load, sink.state.stock3, unload3Sink.data.moved);

// A crash, one transaction too: the truck's intactness for one of the router's crashes, which the router shows.
export const crashSource = transaction("crashSource", { initiator: truck, responder: source, onPart: "loss" });
crashSource.move(truck.state.intact, source.state.crashes, 1);
export const crashFactory = transaction("crashFactory", { initiator: truck, responder: factory, onPart: "loss" });
crashFactory.move(truck.state.intact, factory.state.crashes, 1);
export const crashSink = transaction("crashSink", { initiator: truck, responder: sink, onPart: "loss" });
crashSink.move(truck.state.intact, sink.state.crashes, 1);

/*
 * A visit, decided by the truck in the rules' order: its one `enter` at each router class (a paused run refuses the
 * visit). First the arrival, by guards: a hop over no link crashes the truck (which the router shows, from its
 * own `crashes`), and a crashed truck holds no arm, so its visit is refused; a tap again at the same router logs
 * it; any other arrival, over a link or the first of the round, logs it and pays the duty (on the first, from an empty
 * load: nothing). Then the cargo, by match on the truck's colour: unload where the router takes it, if the truck
 * carries cargo (step 5), else load where it makes it (step 6), else nothing. An empty truck at a factory whose input
 * and output are its colour skips the unload's arm, whose guards then hold no arm, and loads.
 *
 * A first visit, whose log is empty, is neither a crash nor a tap again, as reading past an empty ring fails a
 * condition. The hop does not test the links: the crash before it already did.
 */
const fresh = truck.state.intact.atLeast(1);
const last = truck.state.visits.last();
const pay = truck.state.load.subtractClamped(game.info.duty);
const carries = truck.state.load.atLeast(1);

truck.onEnter(source, (self, router) => guards(
  [all(fresh, last.isNot(router.state.id), last.notInBits(router.state.links)), crashSource.start(router)],
  [all(fresh, last.is(router.state.id)), [self.state.visits.append(router.state.id),
    match(self.info.colour, [router.state.out, loadSource.start(router, { moved: most })], [any, []])]],
  [fresh, [self.state.visits.append(router.state.id), pay,
    match(self.info.colour, [router.state.out, loadSource.start(router, { moved: most })], [any, []])]],
));

truck.onEnter(factory, (self, router) => guards(
  [all(fresh, last.isNot(router.state.id), last.notInBits(router.state.links)), crashFactory.start(router)],
  [all(fresh, last.is(router.state.id)), [self.state.visits.append(router.state.id), match(self.info.colour,
    [router.state.in1, guards([carries, unload1Factory.start(router, { moved: self.state.load })])],
    [router.state.in2, guards([carries, unload2Factory.start(router, { moved: self.state.load })])],
    [router.state.out, loadFactory.start(router, { moved: most })], [any, []])]],
  [fresh, [self.state.visits.append(router.state.id), pay, match(self.info.colour,
    [router.state.in1, guards([carries, unload1Factory.start(router, { moved: self.state.load })])],
    [router.state.in2, guards([carries, unload2Factory.start(router, { moved: self.state.load })])],
    [router.state.out, loadFactory.start(router, { moved: most })], [any, []])]],
));

truck.onEnter(sink, (self, router) => guards(
  [all(fresh, last.isNot(router.state.id), last.notInBits(router.state.links)), crashSink.start(router)],
  [all(fresh, last.is(router.state.id)), [self.state.visits.append(router.state.id), match(self.info.colour,
    [router.state.in1, unload1Sink.start(router, { moved: self.state.load })],
    [router.state.in2, unload2Sink.start(router, { moved: self.state.load })],
    [router.state.in3, unload3Sink.start(router, { moved: self.state.load })], [any, []])]],
  [fresh, [self.state.visits.append(router.state.id), pay, match(self.info.colour,
    [router.state.in1, unload1Sink.start(router, { moved: self.state.load })],
    [router.state.in2, unload2Sink.start(router, { moved: self.state.load })],
    [router.state.in3, unload3Sink.start(router, { moved: self.state.load })], [any, []])]],
));

// The round ends when the root pauses the run.
export default definePackage({
  root: "full",
  allowPause: true,
  pausedEvents: "discard",
  classes: [organizer, source, factory, sink, truck],
  adapters: {
    organizer: { generic: "./organizer-generic.ts" },
    source: { generic: "./source-generic.ts", rg_box: "./source-rg-box.ts" },
    factory: { generic: "./factory-generic.ts", rg_box: "./factory-rg-box.ts" },
    sink: { generic: "./sink-generic.ts", rg_box: "./sink-rg-box.ts" },
  },
});
