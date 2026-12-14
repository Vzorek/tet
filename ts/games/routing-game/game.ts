import {
  all, definePackage, deviceClass, event, gameTime, guards, least, match, minus, setup, transaction, number, log, time, Sum, Flag,
  defineGame,
} from "../authoring.js";

/*
 * The routing game ("Build a Rocket") from the outdoor game: routers
 * run one process that turns input cargo into output cargo over time, and RFID cards (trucks) carry one colour of cargo
 * between linked routers. A router is a source (an output only), a factory (up to two inputs and an output) or the
 * sink, the goal (up to three inputs, no output), each its own class.
 * The round is won when the sink completes its process once, and
 * every router shows it; it ends when its time runs out, a pause of the game's schedule. The rules are in ts/games/routing-game/RULES.md; the README maps them, and says where this
 * departs from them.
 *
 * A truck is a guest (docs/cards.md): a card whose cargo's colour is the colour of the setup row that matched it,
 * a colour row matching the colour written on the card's persistent page;
 * a card matched by a UID or marking-only row has none, and its setup fails. Every card
 * plays the one `truck` class for now; white cards are left out.
 * One class per colour waits for class templates. Its load, crash and visit log live on the card. The card decides what a
 * visit does: its `enter` at a router runs the whole visit, and the cargo it moves is one transaction with the router,
 * resolved whole within the visit.
 */

// The routers, by their persistent names (docs/sessions.md), which their setup rows match; their links, a fixed network
// the setup gives, each link both ways (setup.graph). A router's letter, which it shows, is its name as a letter. At most
// 31 routers, so that a truck's log holds a router's place in 5 bits beside the empty slot's all-ones.
const routers = setup.names({ min: 2, max: 31 });
const network = setup.graph(routers, { edges: { max: 64 } });
const letters = { values: { A: 0, B: 1, C: 2, D: 3, E: 4, F: 5, G: 6, H: 7, I: 8, J: 9, K: 10, L: 11, M: 12, N: 13, O: 14, P: 15, Q: 16, R: 17, S: 18, T: 19, U: 20, V: 21, W: 22, X: 23, Y: 24, Z: 25 } };
// A router's colours, and a card's. An input a router does not have is none.
const colours = { values: { gray: 1, blue: 2, purple: 3, pink: 4, red: 5, orange: 6, yellow: 7, green: 8, brown: 9 } };
const slots = { values: { none: 0, gray: 1, blue: 2, purple: 3, pink: 4, red: 5, orange: 6, yellow: 7, green: 8, brown: 9 } };

// The bound on storage and on what one visit moves: it only keeps the arithmetic bounded, as the original's storage
// capacity is shown, never enforced.
const most = 1000;

// The round's game-wide values: the duty of a hop, which every
// truck reads; the round's length in seconds, after which the schedule pauses the game; and the win, which the sink
// sets and every router shows, as the original's `GameWasWon` broadcast.
export const game = defineGame({
  params: { duty: setup.number({ min: 0, max: 15 }), round: setup.number({ min: 1, max: 65_535 }) },
  state: { global: { won: Flag() } },
});
const won = game.state.global.won;

// What every router has. Its place among the routers, from its name, and its links, a bit per linked router (bit `i`
// for the `i`-th of `routers`), which the setup tool works out from the network, are neighborhood state that only a
// visiting truck reads, so the build advertises neither over the radio. Its letter is only shown. Completed runs
// (`executions_complete`) only grow: an unbounded counter. It becomes `monotonic.counter({}, 0)` once the monotonic
// scope is built.
const router = setup.fromIdentifier("router", routers);
const id = number({ min: 0, max: 30 }, router);
const links = number(network.neighbours(router));
const letter = setup.number({ min: 0, max: 25 }, setup.fromIdentifier("letter", letters));
const busy = number({ min: 0, max: 1 }, 0);
const completed = Sum(0);
// Crashes here, one per truck that crashed, which the box's crash cue reads: a visit's state shows the router only so.
const crashes = number({ min: 0, max: 65_535 }, 0);
// The process's duration in ms (the round's seconds × 1000), storage capacity of each colour, which the router shows
// and the original never enforces, and the units of each input and of the output per run.
const duration = setup.number({ min: 1000, max: 3_600_000 });
const capacity = setup.number({ min: 0, max: most });
const stock = number({ min: 0, max: most }, 0);

export const source = deviceClass({
  name: "source",
  params: { letter, duration, capacity, outAmount: setup.number({ min: 0, max: most }) },
  state: {
    local: {
      busy,
      crashes,
      stockOut: stock,
    },
    neighborhood: {
      id,
      links,
      out: number(setup.number({ min: 1, max: 9 }, colours)),
    },
    global: { completed },
  },
});
export const factory = deviceClass({
  name: "factory",
  params: { letter, duration, capacity, in1Amount: setup.number({ min: 0, max: most }),
    in2Amount: setup.number({ min: 0, max: most }),
    outAmount: setup.number({ min: 0, max: most }) },
  state: {
    local: {
      busy,
      crashes,
      stock1: stock,
      stock2: stock,
      stockOut: stock,
    },
    neighborhood: {
      id,
      links,
      in1: number(setup.number({ min: 1, max: 9 }, colours)),
      in2: number(setup.number({ min: 0, max: 9 }, slots)),
      out: number(setup.number({ min: 1, max: 9 }, colours)),
    },
    global: { completed },
  },
});
// The goal.
export const sink = deviceClass({
  name: "sink",
  params: { letter, duration, in1Amount: setup.number({ min: 0, max: most }),
    in2Amount: setup.number({ min: 0, max: most }),
    in3Amount: setup.number({ min: 0, max: most }) },
  state: {
    local: {
      busy,
      crashes,
      stock1: stock,
      stock2: stock,
      stock3: stock,
    },
    neighborhood: {
      id,
      links,
      in1: number(setup.number({ min: 1, max: 9 }, colours)),
      in2: number(setup.number({ min: 0, max: 9 }, slots)),
      in3: number(setup.number({ min: 0, max: 9 }, slots)),
    },
    global: { completed },
  },
});

// The process starts when it is not running and storage holds its inputs (`handle_tick`), consuming them; a source has
// none, so only `busy` guards it. It finishes `duration` after the game time its start recorded: `start` schedules
// `finish`, which the router then makes itself, and whose guard replay checks (docs/rules.md).
const sourceDone = source.timer("finish");
source.on("start", [source.state.local.busy.set(1), sourceDone.start(source.params.duration)])
  .precondition(source.state.local.busy.atMost(0));
source.on(sourceDone, [source.state.local.busy.set(0),
  source.state.global.completed.add(1), source.state.local.stockOut.add(source.params.outAmount)])
  .precondition(source.state.local.busy.atLeast(1));

const f = factory.state;
const factoryDone = factory.timer("finish");
factory.on("start", [f.local.busy.set(1), f.local.stock1.subtract(factory.params.in1Amount),
  f.local.stock2.subtract(factory.params.in2Amount), factoryDone.start(factory.params.duration)])
  .precondition(all(f.local.busy.atMost(0), f.local.stock1.atLeast(factory.params.in1Amount),
  f.local.stock2.atLeast(factory.params.in2Amount)));
factory.on(factoryDone, [f.local.busy.set(0), f.global.completed.add(1),
  f.local.stockOut.add(factory.params.outAmount)])
  .precondition(f.local.busy.atLeast(1));

// The sink's completion wins the round, as RULES.md words it: it raises the game's Flag, which spreads from
// neighbor to neighbor to every router, however far from the sink or the root, and each router shows it.
const s = sink.state;
const sinkDone = sink.timer("finish");
sink.on("start", [s.local.busy.set(1),
  s.local.stock1.subtract(sink.params.in1Amount), s.local.stock2.subtract(sink.params.in2Amount), s.local.stock3.subtract(sink.params.in3Amount),
  sinkDone.start(sink.params.duration)])
  .precondition(all(s.local.busy.atMost(0), s.local.stock1.atLeast(sink.params.in1Amount),
  s.local.stock2.atLeast(sink.params.in2Amount), s.local.stock3.atLeast(sink.params.in3Amount)));
sink.on(sinkDone, [s.local.busy.set(0), s.global.completed.add(1), won.raise()]).precondition(s.local.busy.atLeast(1));

/*
 * A truck: its colour, the one its setup row matched the card by (not read from the card itself), a load, whether it is
 * intact and its last eight visits: where, when, its load on arrival and the duty charged (step 7). The
 * truck capacity is the declared max of
 * `load`, which caps what a visit loads.
 */
export const truck = deviceClass({
  name: "truck", guest: true,
  params: { colour: setup.number({ min: 1, max: 9 }, setup.fromIdentifier("colour", colours)) },
  state: { local: {
    load: number({ min: 0, max: 6 }, 0),
    intact: number({ min: 0, max: 1 }, 1),
    visits: log(8, { where: { max: 30 }, when: time(), load: { max: 6 }, duty: { max: 15 } }),  // where: a router id
  } },
});

// The cargo of a visit, one transaction with the router: the whole load into the storage of the input that takes its
// colour, as much as fits, or as much as the output's storage has, up to the truck's room (its capacity, the declared max
// of `load`). The router says in its answer how many; the truck writes that, the router the same least of the two.
const { load: aboard } = truck.state.local;
type Stock = typeof f.local.stock1;
const unload = (into: Stock) => {
  const fits = least(aboard, minus(into.max, into));
  const t = transaction({ onPart: "assumeFailed", answer: { n: event.u32(0, aboard.max, fits) } });
  return t.request(aboard.subtract(t.answer.n)).response(into.add(fits));
};
const load = (from: Stock) => {
  const fits = least(from, minus(aboard.max, aboard));
  const t = transaction({ onPart: "assumeFailed", answer: { n: event.u32(0, aboard.max, fits) } });
  return t.request(aboard.add(t.answer.n)).response(from.subtract(fits));
};
const loadSource = load(source.state.local.stockOut);
const unload1Factory = unload(f.local.stock1);
const unload2Factory = unload(f.local.stock2);
const loadFactory = load(f.local.stockOut);
const unload1Sink = unload(s.local.stock1);
const unload2Sink = unload(s.local.stock2);
const unload3Sink = unload(s.local.stock3);

// A crash, one transaction too: the truck's intactness for one of the router's crashes, which the router shows.
const crash = (crashes: typeof f.local.crashes) => transaction({ onPart: "assumeFailed" })
  .request(truck.state.local.intact.subtract(1)).response(crashes.add(1));
const crashSource = crash(source.state.local.crashes);
const crashFactory = crash(f.local.crashes);
const crashSink = crash(s.local.crashes);

/*
 * A visit, decided by the truck in the order of RULES.md: its one `enter` at each router class (a paused run refuses the
 * visit). First the arrival, by guards: a hop over no link crashes the truck (which the router shows, from its
 * own `crashes`), and a crashed truck holds no arm, so its visit is refused; a tap again at the same router logs
 * it; any other arrival, over a link or the first of the round, logs it and pays the duty (on the first, from an empty
 * load: nothing). Then the cargo, by match on the truck's colour: unload where the router takes it, if the truck
 * carries cargo (step 5), else load where it makes it (step 6), else nothing. An empty truck at a factory whose input
 * and output are its colour skips the unload's arm, whose guards then hold no arm, and loads.
 *
 * A first visit, whose log is empty, is neither a crash nor a tap again, as reading past an empty log fails a
 * condition. The hop does not test the links: the crash before it already did.
 */
const fresh = truck.state.local.intact.atLeast(1);
const last = truck.state.local.visits.last().where;
const pay = truck.state.local.load.subtractClamped(game.params.duty);
const carries = truck.state.local.load.atLeast(1);

truck.onEnter(source, (self, router) => guards()
  .when(all(fresh, last.isNot(router.state.id), last.notInBits(router.state.links)), crashSource)
  .when(all(fresh, last.is(router.state.id)), [self.state.local.visits.append({ where: router.state.id, load: aboard, duty: 0 }),
    match(self.params.colour).when(router.state.out, loadSource).else([])])
  .when(fresh, [self.state.local.visits.append({ where: router.state.id, load: aboard, duty: game.params.duty }), pay,
    match(self.params.colour).when(router.state.out, loadSource).else([])]));

truck.onEnter(factory, (self, router) => guards()
  .when(all(fresh, last.isNot(router.state.id), last.notInBits(router.state.links)), crashFactory)
  .when(all(fresh, last.is(router.state.id)), [self.state.local.visits.append({ where: router.state.id, load: aboard, duty: 0 }), match(self.params.colour)
    .when(router.state.in1, guards().when(carries, unload1Factory))
    .when(router.state.in2, guards().when(carries, unload2Factory))
    .when(router.state.out, loadFactory).else([])])
  .when(fresh, [self.state.local.visits.append({ where: router.state.id, load: aboard, duty: game.params.duty }), pay, match(self.params.colour)
    .when(router.state.in1, guards().when(carries, unload1Factory))
    .when(router.state.in2, guards().when(carries, unload2Factory))
    .when(router.state.out, loadFactory).else([])]));

truck.onEnter(sink, (self, router) => guards()
  .when(all(fresh, last.isNot(router.state.id), last.notInBits(router.state.links)), crashSink)
  .when(all(fresh, last.is(router.state.id)), [self.state.local.visits.append({ where: router.state.id, load: aboard, duty: 0 }), match(self.params.colour)
    .when(router.state.in1, unload1Sink)
    .when(router.state.in2, unload2Sink)
    .when(router.state.in3, unload3Sink).else([])])
  .when(fresh, [self.state.local.visits.append({ where: router.state.id, load: aboard, duty: game.params.duty }), pay, match(self.params.colour)
    .when(router.state.in1, unload1Sink)
    .when(router.state.in2, unload2Sink)
    .when(router.state.in3, unload3Sink).else([])]));

// The round ends when its time runs out: the schedule's pause at game time `round`. It is prepared, so every router
// takes it by its own clock, also one out of the root's reach, and counts down to it (`game.left`). A paused run refuses
// every visit.
export default definePackage({
  root: "full",
  schedule: [{ do: "pause", at: gameTime(game.params.round), prepared: true }],
  classes: [source, factory, sink, truck],
  adapters: {
    game: { generic: "./game-generic.ts" },
    source: { generic: "./source-generic.ts", rg_box: "./source-rg-box.ts" },
    factory: { generic: "./factory-generic.ts", rg_box: "./factory-rg-box.ts" },
    sink: { generic: "./sink-generic.ts", rg_box: "./sink-rg-box.ts" },
  },
});
