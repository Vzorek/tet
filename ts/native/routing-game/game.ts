import { all, definePackage, DeviceClass, event, global, local, neighborhood, object, sequence, setup } from "../authoring.js";

/*
 * The routing game ("Build a Rocket") from the outdoor game, rules only: routers run one process that turns
 * input cargo into output cargo over time, and RFID cards (trucks) carry one colour of cargo between linked routers.
 * Source, Factory and Destination are not separate rules: as in the original `rg::get_active`, a router without
 * process inputs is a Source, one without outputs a Destination, any other a Factory. The round is won when a
 * Destination completes its process (`rg::is_victory`). See tet/docs/routing-game.md for the full mapping and gaps.
 *
 * GAP (guests): a card is not a guest here, so its cargo is not replicated state. The reader's device adapter
 * reads the card, decides the visit by the original rules, and submits the router's half of it: a load or an unload
 * with the card's id and amount as recorded inputs. The card's own half (its new load and last router) is written
 * back by the device adapter outside any history. Nothing ties an unload to the load that filled the card, so a card
 * whose write was lost, or a copied card, can deliver the same cargo twice, and partitioned routers cannot notice.
 */
export const router = new DeviceClass("router", {
  info: object({
    // Router letter, and the routers linked to it as a bit mask (bit 0 = A). The round's topology lives in setup.
    id: neighborhood.number({ min: 0, max: 25 }, setup.fromBundle("router", { values: {
      A: 0, B: 1, C: 2, D: 3, E: 4, F: 5, G: 6, H: 7, I: 8, J: 9, K: 10, L: 11, M: 12,
      N: 13, O: 14, P: 15, Q: 16, R: 17, S: 18, T: 19, U: 20, V: 21, W: 22, X: 23, Y: 24, Z: 25,
    } })),
    links: local.number({ min: 0, max: 0x3ffffff }, setup.fromBundle("links")),
    // The router's process (one per router; the original allows a list): cargo consumed and produced per run,
    // and its duration in seconds.
    duration: local.number({ min: 1, max: 3600 }, setup.fromBundle("duration")),
    inGray: local.number({ min: 0, max: 10 }, setup.fromBundle("inGray")),
    inBlue: local.number({ min: 0, max: 10 }, setup.fromBundle("inBlue")),
    inPurple: local.number({ min: 0, max: 10 }, setup.fromBundle("inPurple")),
    inPink: local.number({ min: 0, max: 10 }, setup.fromBundle("inPink")),
    inRed: local.number({ min: 0, max: 10 }, setup.fromBundle("inRed")),
    inOrange: local.number({ min: 0, max: 10 }, setup.fromBundle("inOrange")),
    inYellow: local.number({ min: 0, max: 10 }, setup.fromBundle("inYellow")),
    inGreen: local.number({ min: 0, max: 10 }, setup.fromBundle("inGreen")),
    outGray: local.number({ min: 0, max: 10 }, setup.fromBundle("outGray")),
    outBlue: local.number({ min: 0, max: 10 }, setup.fromBundle("outBlue")),
    outPurple: local.number({ min: 0, max: 10 }, setup.fromBundle("outPurple")),
    outPink: local.number({ min: 0, max: 10 }, setup.fromBundle("outPink")),
    outRed: local.number({ min: 0, max: 10 }, setup.fromBundle("outRed")),
    outOrange: local.number({ min: 0, max: 10 }, setup.fromBundle("outOrange")),
    outYellow: local.number({ min: 0, max: 10 }, setup.fromBundle("outYellow")),
    outGreen: local.number({ min: 0, max: 10 }, setup.fromBundle("outGreen")),
  }),
  state: object({
    // Storage per cargo colour. The original's per-material capacity is shown but never enforced; the range only
    // keeps the u32 arithmetic bounded.
    gray: global.number({ min: 0, max: 1000 }, 0),
    blue: global.number({ min: 0, max: 1000 }, 0),
    purple: global.number({ min: 0, max: 1000 }, 0),
    pink: global.number({ min: 0, max: 1000 }, 0),
    red: global.number({ min: 0, max: 1000 }, 0),
    orange: global.number({ min: 0, max: 1000 }, 0),
    yellow: global.number({ min: 0, max: 1000 }, 0),
    green: global.number({ min: 0, max: 1000 }, 0),
    // The process is idle or busy (exactly one is 1): a guard can only test "at least", so each state has a field.
    idle: local.number({ min: 0, max: 1 }, 1),
    busy: local.number({ min: 0, max: 1 }, 0),
    // Game second at which the running process started, as the device adapter read it; display and restart only.
    startedAt: local.number({ min: 0, max: 86400 }, 0),
    // Completed runs (`executions_complete`). A Destination with one completed run has won the round.
    completed: global.number({ min: 0, max: 100000 }, 0),
    // Cards refused for an invalid hop.
    crashes: global.number({ min: 0, max: 100000 }, 0),
  }),
});

const r = router;

// A card visit that unloads: the card's id, the cargo left after the duty for the hop, and the router it came from.
// Only a router whose process consumes the colour accepts it; that guard reads immutable info, so it is stable.
// GAP: the hop's legality (linked routers, `are_neighbors`) and the duty are checked by the device adapter on the card's
// data; a rule cannot test a bit of `links` against a recorded input.
const unload = event.capture({ card: event.u32(0, 65535), amount: event.u32(1, 6), from: event.u32(0, 25) });
const unloadGray = r.state.gray.add(unload.amount);
r.registerEvent("unloadGray", unload, r.info.inGray.atLeast(1), unloadGray, unloadGray);
const unloadBlue = r.state.blue.add(unload.amount);
r.registerEvent("unloadBlue", unload, r.info.inBlue.atLeast(1), unloadBlue, unloadBlue);
const unloadPurple = r.state.purple.add(unload.amount);
r.registerEvent("unloadPurple", unload, r.info.inPurple.atLeast(1), unloadPurple, unloadPurple);
const unloadPink = r.state.pink.add(unload.amount);
r.registerEvent("unloadPink", unload, r.info.inPink.atLeast(1), unloadPink, unloadPink);
const unloadRed = r.state.red.add(unload.amount);
r.registerEvent("unloadRed", unload, r.info.inRed.atLeast(1), unloadRed, unloadRed);
const unloadOrange = r.state.orange.add(unload.amount);
r.registerEvent("unloadOrange", unload, r.info.inOrange.atLeast(1), unloadOrange, unloadOrange);
const unloadYellow = r.state.yellow.add(unload.amount);
r.registerEvent("unloadYellow", unload, r.info.inYellow.atLeast(1), unloadYellow, unloadYellow);
const unloadGreen = r.state.green.add(unload.amount);
r.registerEvent("unloadGreen", unload, r.info.inGreen.atLeast(1), unloadGreen, unloadGreen);

// A card visit that loads: only a router producing the colour loads it, and only cargo in storage. The card has
// already left with the cargo when replay finds the stock short, so reconciliation keeps the load and clamps the
// debit (the stress games' convention). The device adapter limits the amount to the card's capacity of six.
const load = event.capture({ card: event.u32(0, 65535), amount: event.u32(1, 6) });
r.registerEvent("loadGray", load, all(r.info.outGray.atLeast(1), r.state.gray.atLeast(load.amount)),
  r.state.gray.subtract(load.amount), r.state.gray.subtractClamped(load.amount));
r.registerEvent("loadBlue", load, all(r.info.outBlue.atLeast(1), r.state.blue.atLeast(load.amount)),
  r.state.blue.subtract(load.amount), r.state.blue.subtractClamped(load.amount));
r.registerEvent("loadPurple", load, all(r.info.outPurple.atLeast(1), r.state.purple.atLeast(load.amount)),
  r.state.purple.subtract(load.amount), r.state.purple.subtractClamped(load.amount));
r.registerEvent("loadPink", load, all(r.info.outPink.atLeast(1), r.state.pink.atLeast(load.amount)),
  r.state.pink.subtract(load.amount), r.state.pink.subtractClamped(load.amount));
r.registerEvent("loadRed", load, all(r.info.outRed.atLeast(1), r.state.red.atLeast(load.amount)),
  r.state.red.subtract(load.amount), r.state.red.subtractClamped(load.amount));
r.registerEvent("loadOrange", load, all(r.info.outOrange.atLeast(1), r.state.orange.atLeast(load.amount)),
  r.state.orange.subtract(load.amount), r.state.orange.subtractClamped(load.amount));
r.registerEvent("loadYellow", load, all(r.info.outYellow.atLeast(1), r.state.yellow.atLeast(load.amount)),
  r.state.yellow.subtract(load.amount), r.state.yellow.subtractClamped(load.amount));
r.registerEvent("loadGreen", load, all(r.info.outGreen.atLeast(1), r.state.green.atLeast(load.amount)),
  r.state.green.subtract(load.amount), r.state.green.subtractClamped(load.amount));

// A card that arrives from a router not linked to this one crashes (the card is marked invalid for the round).
// The card's mark is the device adapter's write; the router only reports the crash.
const crash = event.capture({ card: event.u32(0, 65535) });
const crashed = r.state.crashes.add(1);
r.registerEvent("crash", crash, r.state.crashes.atLeast(0), crashed, crashed);

// The process starts when it is idle and storage holds every input (`handle_tick`), consuming them. A Source has no
// inputs, so only `idle` guards it.
// GAP (since / periodic flows): the duration is not a rule. `elapsed(ms)` compares the event's recorded game time
// with a constant, and no rule can compare it with the time a field recorded at start, so the device adapter's tick
// submits `finish` once `duration` seconds have passed by its game time. `startedAt` is the device adapter's reading,
// kept for display and restart, not trusted by any rule.
const start = event.capture({ at: event.u32(0, 86400) });
const startGuard = all(
  r.state.idle.atLeast(1),
  r.state.gray.atLeast(r.info.inGray),
  r.state.blue.atLeast(r.info.inBlue),
  r.state.purple.atLeast(r.info.inPurple),
  r.state.pink.atLeast(r.info.inPink),
  r.state.red.atLeast(r.info.inRed),
  r.state.orange.atLeast(r.info.inOrange),
  r.state.yellow.atLeast(r.info.inYellow),
  r.state.green.atLeast(r.info.inGreen),
);
const consume = sequence(
  r.state.idle.subtract(1),
  r.state.busy.add(1),
  r.state.startedAt.set(start.at),
  r.state.gray.subtract(r.info.inGray),
  r.state.blue.subtract(r.info.inBlue),
  r.state.purple.subtract(r.info.inPurple),
  r.state.pink.subtract(r.info.inPink),
  r.state.red.subtract(r.info.inRed),
  r.state.orange.subtract(r.info.inOrange),
  r.state.yellow.subtract(r.info.inYellow),
  r.state.green.subtract(r.info.inGreen),
);
// A start whose inputs a reordered load took away never ran: nothing is consumed and the process stays idle.
r.registerEvent("start", start, startGuard, consume, sequence());

// The running process finishes, adding its outputs to storage.
const produce = sequence(
  r.state.busy.subtract(1),
  r.state.idle.add(1),
  r.state.completed.add(1),
  r.state.gray.add(r.info.outGray),
  r.state.blue.add(r.info.outBlue),
  r.state.purple.add(r.info.outPurple),
  r.state.pink.add(r.info.outPink),
  r.state.red.add(r.info.outRed),
  r.state.orange.add(r.info.outOrange),
  r.state.yellow.add(r.info.outYellow),
  r.state.green.add(r.info.outGreen),
);
r.registerEvent("finish", r.state.busy.atLeast(1), produce, sequence());

// The round ends when the root pauses the run; a visit a device made after that, unaware, does not count.
export default definePackage({
  root: "full",
  allowPause: true,
  pausedEvents: "discard",
  // Visits after the round's end are skipped whole, as the original game refuses them: the root reconciles them.
  remoteReconciliation: "always",
  classes: [router],
  adapters: { router: { generic: "./router-generic.ts" } },
});
