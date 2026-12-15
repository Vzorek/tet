// One simulated game: the Wasm engine, the simulated players' movement, and what the admin's page asks of a service and
// its root. It runs in a worker (worker.js) and in Node's tests. See docs/tutorial.md and docs/app.md.
import { follow, followAll, fromBuilt, mostSetups, setupFields } from "../../admin/web/setups.js";
import { buttonsFor } from "./buttons.js";

export { adapterFile, buttonsFor, buttonsOf } from "./buttons.js";

const stepMs = 100;
/// The most entries the god view's event log keeps: the oldest go first.
const mostEvents = 5000;
/// The map the scenario's devices that stay in one place are put on, as the admin's page names a first map.
const fieldName = "Playing field";

/** Each class's values by name, from a names table (docs/compiler.md). */
export function valuesOf(names) {
  const classes = new Map(), out = new Map();

  for (const line of names.split("\n")) {
    const [kind, index, code, name] = line.split(" ");

    if (kind === "class") {
      classes.set(index, code);
      out.set(code, []);
    }

    if (kind === "value")
      out.get(classes.get(index))?.push(name);

    // The organizer's to change while the game runs, so neither a device's state nor the scenario's; it follows its value.
    if (kind === "param" && name === "runtime")
      out.get(classes.get(index))?.pop();
  }

  return out;
}

/** Per class, its fields' names by code. */
function fieldNames(names) {
  const out = new Map();

  for (const line of names.split("\n")) {
    const [kind, index, code, name] = line.split(" ");

    if (kind === "value")
      out.set(index + " " + code, name);
  }

  return out;
}

/** Random numbers from 0 to 1 (mulberry32). */
function randomNumbers(seed) {
  let state = seed >>> 0;

  return () => {
    state = (state + 0x6d2b79f5) >>> 0;
    let t = Math.imul(state ^ (state >>> 15), state | 1);
    t ^= t + Math.imul(t ^ (t >>> 7), t | 61);
    return ((t ^ (t >>> 14)) >>> 0) / 4294967296;
  };
}

/**
 * What a player near `device` sees of it: its lights, as `{"leds":["#rrggbb",...]}` by group, if its render lit any;
 * else its text.
 */
function seen(device) {
  return device.lit && Object.keys(device.lit).length ? JSON.stringify(device.lit) : device.shown ?? "";
}

export class SimulatedGame {
  /**
   * `game` is `{hex, names, name, scenario, players, buttons?, lines?, setups?, setup?, kept?}`: `players` is the default export of players.ts,
   * `buttons` what `buttonsOf` gives, `lines` the line of players.ts of each of the lines that run, and `kept` what `keep` gave in the
   * game played before: its workspace, what Prepare made of the scenario's setup there, and the session it made. `setups` are the game's
   * own, as `tet build` writes them, which stand in Prepare beside the scenario's; `setup` is the number and name of a bundle's setup that
   * the scenario is made of, in place of "Scenario".
   */
  constructor(module, game) {
    this.module = module;
    this.game = game;
    this.scenario = game.scenario;
    this.devices = game.scenario.devices;
    this.engine = new module.TetSimulator(game.hex, JSON.stringify({ ...game.scenario, admin: true,
      devices: this.devices.map(device => ({ ...device, on: !device.joinsAt })) }));
    this.workspace = game.kept?.workspace ?? "";
    this.frozen = false;  // Paused by the page: time stands, though the root's game runs on.
    this.names = fieldNames(game.names);
    this.valuesOf = valuesOf(game.names);
    this.due = [];       // What simulated players do, done between steps: the engine is busy while it calls them.
    this.players = new Map();
    // The cards as the engine lists them: the loose ones, then each device's.
    this.cardsOf = [...(game.scenario.cards ?? []), ...this.devices.flatMap(device => device.cards ?? [])];
    this.holders = new Map(); // By card, the player who holds it to a reader.
    this.problem = "";
    this.startedAt = null;
    this.events = [];    // The god view's event log (docs/tet.md#agents-in-the-app): what changed, and who did what.
    this.told = new Map();
    this.read();
  }

  /** The admin's own way from a setup to a paused game on the root, then the time devices take to join. */
  prepare() {
    const pairs = values => Object.entries(values ?? {}).map(([key, value]) => `${key}=${value}`);
    // A device with a persistent name has its row by that name, whose values may come from it (docs/setups.md). Each row says its
    // device's class, so that the setup, and a bundle of it, says what each device plays; the root, the first, has none.
    const rows = this.devices.filter((device, at) => at > 0 && device.device !== false && (device.className || device.values)).map(device =>
      [device.identifier ? `name=${device.identifier}` : this.frame.devices[this.devices.indexOf(device)].id,
        ...(device.className ? [device.className] : []), ...pairs(device.values)].join(" "));
    // A card with a class has its row: by the colour and marking on it, else by its id (docs/cards.md).
    const cards = this.frame.cards.filter(card => card.className).map(card => [
      ...(card.colour || card.marking ? [card.colour && `colour=${card.colour}`, card.marking && `marking=${card.marking}`]
        .filter(Boolean) : [`uid=${card.id.replaceAll(":", "")}`]),
      card.className, ...pairs(this.cardsOf[card.index].values)].join(" "));
    const name = this.game.name;
    const list = JSON.parse(this.module.inspectPackage(this.game.hex));
    const must = (result, what) => {
      if (result.status && result.status !== 200)
        throw new Error(`${what}: ${result.error}`);

      return result;
    };
    const workspace = fields => must(this.execute(new URLSearchParams(fields).toString()), "The setup");
    const root = fields => {
      const { status, body } = this.ask(new URLSearchParams(fields).toString());
      return must({ ...JSON.parse(body), status }, "The game cannot be made ready");
    };
    const observed = () => {
      const { observed } = root({ op: "status" });
      return Object.fromEntries(["mac", "session", "running"].map(key => [key, observed[key]]));
    };
    let { state } = workspace({ op: "list" });

    if (this.game.names)
      ({ state } = workspace({ op: "save-names", revision: state.revision, names: this.game.names }));

    // What Prepare changed in the scenario's setup stays, until the scenario's changes (docs/app.md).
    const own = { name: this.game.setup?.name ?? "Scenario", game: list.name, info: Object.entries(this.scenario.values ?? {}).map(([key, value]) => `${key}=${value}`).join(" "),
      assignments: rows.join("\n"), cards: cards.join("\n") };
    const there = state.setups.find(setup => setup.id === this.game.kept?.setup), { save } = follow(there, this.game.kept?.base ?? null, own);

    // Its number is one that none of the game's own setups has: each of those keeps its own.
    const setups = (this.game.setups ?? []).map(fromBuilt);
    const taken = number => setups.some(one => one.number === number) || state.setups.some(one => one !== there && one.number === number);
    let number = there?.number ?? this.game.setup?.number ?? 1;

    while (taken(number))
      ++number;

    if (save || number !== there.number)
      ({ state } = workspace({ op: "save-setup", revision: state.revision, id: there?.id ?? "", number,
        ...Object.fromEntries(setupFields.map(key => [key, (save ?? there)[key]])) }));

    const setup = there ? state.setups.find(one => one.id === there.id) : state.setups.at(-1);

    // The session that the game before made goes, with its runs on a root that is gone: the kept workspace does not fill up.
    if (state.sessions.some(one => one.id === this.game.kept?.session))
      ({ state } = workspace({ op: "delete-session", revision: state.revision, id: this.game.kept.session, runs: "1" }));

    // The game's own setups beside it, as far as the workspace has room: none of them is what is played. The page says which have none.
    const followed = followAll(state, this.game.kept?.setups ?? [], setups), leftOut = [];

    for (const id of followed.gone)
      ({ state } = workspace({ op: "delete-setup", revision: state.revision, id }));

    for (const one of followed.save)
      if (one.id || state.setups.length < mostSetups)
        ({ state } = workspace({ op: "save-setup", revision: state.revision, ...one }));
      else
        leftOut.push(one.name);

    ({ state } = workspace({ op: "create-session", revision: state.revision, name, seed: 1, setup: setup.id }));
    const prepared = state.sessions.at(-1);
    this.preparation = { setup: setup.id, base: own, session: prepared.id, setups, leftOut };
    const { artifact } = workspace({ op: "export-session-setup", id: prepared.id, revision: state.revision });
    const { object } = root({ op: "upload", ...observed(), artifact });
    const { runtime } = root({ op: "create", ...observed(), setup: object.slice(-4) });
    workspace({ op: "record-session", revision: state.revision, id: prepared.id, session: runtime.id,
      game: runtime.game, content: runtime.content, root: runtime.root });

    const { mac, session } = observed();
    this.session = `${mac}/${session}`;

    for (let waited = 0; waited < 20000 && this.frame.devices.some(d => d.on && d.device && d.status !== "Loaded"); waited += stepMs)
      this.step();

    const failed = this.frame.devices.find(device => device.problem);

    if (failed)
      throw new Error(`${failed.name}: ${failed.problem}`);

    // What stays in one place is on the map where it stands, so that the root, and the root view, place the others by it.
    const field = this.scenario.field ?? { width: 80, height: 60 }, at = (value, size) => Math.round(Math.min(1, Math.max(0, value / size)) * 10000);
    const name16 = [...new TextEncoder().encode(fieldName)].map(byte => byte.toString(16).padStart(2, "0")).join("");
    const fixed = this.devices.map((device, i) => [device, this.frame.devices[i]]).filter(([device]) => !device.player).slice(0, 64);

    if (fixed.length)
      root({ op: "place", ...observed(), devices: fixed.map(([device, { id }]) => `${id}.${name16}.${at(device.x, field.width)}.${at(device.y, field.height)}`).join("_") });

    // The root has heard everyone once, so that the page shows them all.
    for (let i = 0; i < 30; ++i)
      this.step();
  }

  start() {
    this.engine.command("start");
    this.rootRuns = "1";
    this.begin();
  }

  /** The game begins: the players start to walk. */
  begin() {
    this.startedAt = this.frame.timeMs;
    this.devices.forEach((device, i) => { if (!device.joinsAt) this.walk(i); });
  }

  /** What `load` takes again as `kept`, in the next game of the same project. */
  keep() {
    return { workspace: this.workspace, ...this.preparation };
  }

  /** Seconds since the game began. */
  get time() {
    return this.startedAt === null ? 0 : (this.frame.timeMs - this.startedAt) / 1000;
  }

  /** Lets `seconds` pass. */
  play(seconds) {
    const end = this.frame.timeMs + seconds * 1000;

    while (this.frame.timeMs < end)
      this.step();
  }

  step() {
    const before = this.time;

    for (const act of this.due.splice(0))
      act();

    this.engine.advanceTo(this.frame.timeMs + stepMs);
    this.read();
    this.note();
    this.devices.forEach((device, i) => {
      const now = at => at !== undefined && this.startedAt !== null && before < at && this.time >= at;

      if (now(device.joinsAt)) {
        this.engine.power(i, true);
        this.walk(i);
      }

      if (now(device.leavesAt))
        this.engine.power(i, false);
    });
    this.dropFarCards();
    this.look();
  }

  /** How far one reaches to hold a card to a reader, in metres. */
  get reach() { return this.scenario.touch || 3; }

  /** The station with a reader that player `i` touches, the nearest; undefined if none. */
  touching(i) {
    const me = this.frame.devices[i];
    const far = device => Math.hypot(device.x - me.x, device.y - me.y);
    return this.frame.devices.filter(device => device.index !== i && device.on && device.reader && far(device) <= this.reach)
      .sort((a, b) => far(a) - far(b))[0];
  }

  /** The cards player `i` may hold to a reader: their own, and the loose ones. */
  cardsFor(i) {
    return this.frame.cards.filter(card => card.carrier === null || card.carrier === i);
  }

  /** Player `i` holds card `name` to `station`, the one they touch if not given, for `input`: a visit (docs/cards.md). */
  present(i, name, station, input = "") {
    const card = this.cardsFor(i).find(card => card.name === name);
    const who = this.devices[i].name;

    if (!card)
      throw new Error(`${who} has no card called "${name}"; they have ${this.cardsFor(i).map(card => card.name).join(", ") || "none"}`);

    const near = this.touching(i), host = station === undefined ? near
      : this.frame.devices.find(device => device.name === station);

    if (station !== undefined && !host)
      throw new Error(`scenario.json has no device called "${station}"`);

    if (!host || !host.reader)
      throw new Error(station === undefined ? `${who} touches no station with a card reader` : `${station} has no card reader`);

    const me = this.frame.devices[i];

    if (Math.hypot(host.x - me.x, host.y - me.y) > this.reach)
      throw new Error(`${who} is not at touch distance of ${host.name}`);

    const result = this.engine.present(card.index, host.index, input);
    this.holders.set(card.index, i);
    this.read();
    this.tell({ device: who, did: `holds card ${card.name} to ${host.name}`, ...result });
    return result;
  }

  /** Card `index` leaves the reader it lies on. */
  withdraw(index) {
    const holder = this.holders.get(index);
    this.engine.withdraw(index);
    this.holders.delete(index);
    this.read();
    this.tell({ device: holder === undefined ? "" : this.devices[holder].name, did: `takes card ${this.frame.cards[index].name} away` });
  }

  /** A card stays on its reader while whoever holds it there is at touch distance: the others leave theirs. */
  dropFarCards() {
    for (const [index, i] of this.holders) {
      const card = this.frame.cards[index], host = card.host === null ? undefined : this.frame.devices[card.host];
      const me = this.frame.devices[i];

      if (!host || !me.on || Math.hypot(host.x - me.x, host.y - me.y) > this.reach)
        this.withdraw(index);
    }
  }

  read() {
    this.frame = JSON.parse(this.engine.readFrame());

    for (const device of this.frame.devices)
      device.id = device.mac.replaceAll(":", "");
  }

  /** Adds to the god view's event log. */
  tell(entry) {
    this.events.push({ time: Math.round(this.time * 10) / 10, ...entry });

    if (this.events.length > mostEvents)
      this.events.splice(0, this.events.length - mostEvents);
  }

  /** Notes in the event log what changed of each device: on or off, its screen, its state, its error or problem. */
  note() {
    for (const device of this.frame.devices) {
      const now = { on: device.on, shown: device.shown ?? "", state: device.on && device.classIndex !== null ? JSON.stringify(this.stateOf(device)) : "",
        status: device.status ?? "", error: device.error ?? "", problem: device.problem ?? "" };
      const was = this.told.get(device.id) ?? { on: true, shown: "", state: "", status: "", error: "", problem: "" };
      this.told.set(device.id, now);

      for (const key of Object.keys(now))
        if (now[key] !== was[key])
          this.tell({ device: device.name, [key]: key === "state" && now.state ? JSON.parse(now.state) : now[key] });
    }
  }

  /**
   * The god view's event log from second `since` of the game, at most `limit` entries; with `trace`, also the engine's own log, of what
   * the radio carried and who moved, by its handles of devices.
   */
  log(since = 0, limit = 200, trace = false) {
    const entries = this.events.filter(entry => entry.time >= since);

    if (trace) {
      const seconds = ns => this.startedAt === null ? 0 : Math.round((ns / 1e6 - this.startedAt) / 100) / 10;

      for (const item of JSON.parse(this.engine.exportTrace()).log ?? []) {
        const time = seconds(item.time_ns);

        if (time >= since)
          entries.push({ time, kind: item.kind, source: item.source, target: item.target, bytes: item.payload_size });
      }

      entries.sort((a, b) => a.time - b.time);
    }

    return { entries: entries.slice(0, limit), more: Math.max(0, entries.length - limit) };
  }

  /** Device `i` is switched on, and its player walks, or off. */
  power(i, on) {
    this.engine.power(i, on);

    if (on && this.startedAt !== null && !this.players.has(i))
      this.walk(i);

    this.read();
    this.tell({ device: this.frame.devices[i].name, did: on ? "switched on" : "switched off" });
  }

  /** Everyone remembers what the devices near them show. */
  look() {
    const near = this.scenario.near ?? 10;

    for (const [i, player] of this.players) {
      const me = this.frame.devices[i];

      for (const device of this.frame.devices)
        if (device.on && Math.hypot(device.x - me.x, device.y - me.y) <= near)
          player.seen.set(device.name, seen(device));
    }
  }

  /** Player `i` begins to behave as their kind does, from where they stand. */
  walk(i) {
    const { player: kind } = this.devices[i];

    if (!kind)
      return;

    const movement = this.game.players[kind];

    if (!movement)
      throw new Error(`players.ts has no kind of player called "${kind}", which ${this.devices[i].name} is`);

    const ranges = Object.entries(movement.objectives).map(([name, its]) => [`dwellSeconds at "${name}"`, its.dwellSeconds, 0]);

    for (const [what, range, least] of [["speed", movement.speed, 0.001], ...ranges])
      if (!(range?.min >= least && range.max >= range.min))
        throw new Error(`players.ts: the ${what} of "${kind}" needs a min ${least ? "above" : "of at least"} 0, and a max not below it`);

    // The first objective is where they stand; the others are in players.ts's order.
    const names = ["start", ...Object.keys(movement.objectives)];
    const anywhere = from => Object.fromEntries(names.slice(1).filter(name => name !== from).map(name => [name, 1]));
    const player = this.person(i);
    const list = weights => Object.entries(weights ?? {}).map(([name, weight]) => {
      const target = names.indexOf(name);

      if (target < 1)
        throw new Error(`"${kind}" in players.ts has no objective called "${name}"`);

      return { target, weight };
    });
    const ask = (objective, otherwise, call) => {
      try {
        return call(names[objective]);
      } catch (error) {
        this.problem ||= `${this.devices[i].name}: ${this.whereIn(error)}${error.message}`;
        return otherwise;
      }
    };
    const objectives = names.map((name, n) => {
      const its = movement.objectives[name];
      return { position: n ? this.objective(kind, name, its.position, i) : this.devices[i],
        dwellSeconds: n ? its.dwellSeconds : { min: 0, max: 3 },
        transitions: list(its?.transitions ?? anywhere(name)) };
    });
    this.objectives ??= new Map();
    this.objectives.set(i, names);
    this.players.set(i, player);
    this.engine.startObjectiveMovement(i, {
      objectives, speed: movement.speed,
      strategy: objective => ask(objective, [], name => {
        const defaults = movement.objectives[name]?.transitions ?? anywhere(name);
        const next = list(movement.strategy ? movement.strategy(player.hands, name, defaults) : defaults);

        if (next.some(({ weight }) => weight > 0))
          player.let();

        return next;
      }),
      onObjectiveReached: objective => ask(objective, undefined, name => {
        if (objective && !this.frame.devices[i].taken)
          movement.onObjectiveReached?.(player.hands, name);
      }),
    });
  }

  /** The line of players.ts that threw `error`, if it says. */
  whereIn(error) {
    const line = /players\.js:(\d+)/.exec(error.stack ?? "")?.[1];
    return line ? `players.ts, line ${this.game.lines?.[line - 1] ?? line}: ` : "";
  }

  /** Where player `i` of `kind` stands at its objective `name`; a device that is not there is a mistake of players.ts, which `place` says. */
  objective(kind, name, where, i) {
    if (typeof where === "string" && !this.devices.some(device => device.name === where))
      throw Object.assign(new Error(`players.ts: "${kind}" goes to "${where}" for its objective "${name}", but scenario.json has no device called "${where}"; it has ${
        this.devices.map(device => device.name).filter(Boolean).join(", ")}.`), { place: { file: "players.ts", word: where } });

    return this.position(where, i);
  }

  /** A place to stand by an objective: not all on one spot. */
  position(where, i) {
    const at = typeof where === "string" ? this.devices.find(device => device.name === where) : where;

    if (!at)
      throw new Error(`scenario.json has no device called "${where}"`);

    const angle = i * 2.4, away = (this.scenario.touch ?? 3) * 0.6;
    return { x: at.x + away * Math.cos(angle), y: at.y + away * Math.sin(angle) };
  }

  /** What a simulated player may know and do (`Player` in schwi.d.ts). */
  person(i) {
    const game = this, seen = new Map(), held = new Set(), random = randomNumbers((this.scenario.seed ?? 1) * 1000 + i);
    const mine = () => game.frame.devices[i];
    // Taken over, the buttons are somebody else's.
    const its = this.devices[i].className, article = /^[aeiou]/i.test(its) ? "an" : "a";
    const one = (button, kind, all) => {
      if (all && !all.includes(button))
        throw new Error(`there is no button "${button}" to ${kind}; ${article} ${its} has ${all.join(", ") || "none"}`);
    };
    const buttons = game.game.buttons && buttonsFor(game.game.buttons, its, this.frame.devices[i]?.deviceType);
    const act = what => game.due.push(() => { if (!mine().taken && mine().on) what(); });
    const set = (button, on) => {
      held[on ? "add" : "delete"](button);
      act(() => game.hold(i, button, on));
    };
    return {
      seen, held,
      let: () => { for (const button of [...held]) set(button, false); },
      hands: {
        get name() { return game.devices[i].name; },
        get time() { return game.time; },
        get shown() { return mine().shown ?? ""; },
        get state() {
          const state = game.stateOf(mine()), known = game.valuesOf.get(its) ?? [];
          return new Proxy(state, { get(target, name) {
            if (typeof name === "string" && !known.includes(name))
              throw new Error(`${article} ${its} has no "${name}"; it has ${known.join(", ") || "no values"}`);

            return target[name];
          } });
        },
        random,
        hold: button => { one(button, "hold", buttons?.held); set(button, true); },
        release: button => { one(button, "release", buttons?.held); set(button, false); },
        press: button => { one(button, "press", buttons?.pressed); act(() => game.press(i, button)); },
        get cards() { return game.cardsFor(i).map(card => card.name); },
        present: (card, station, input) => {
          if (!game.cardsFor(i).some(its => its.name === card))
            throw new Error(`${game.devices[i].name} has no card called "${card}"; they have ${game.cardsFor(i).map(its => its.name).join(", ") || "none"}`);

          act(() => {
            try {
              game.present(i, card, station, input);
            } catch (error) {
              game.problem ||= `${game.devices[i].name}: ${error.message}`;
            }
          });
        },
        saw: name => seen.get(name),
      },
    };
  }

  stateOf(device) {
    return Object.fromEntries(device.fields.map(([code, value]) =>
      [this.names.get(device.classIndex + " " + code) ?? String(code), value]));
  }

  /** Somebody else plays player `i` from now on, or gives them back. */
  takeOver(i, taken) {
    if (taken)
      for (const button of this.players.get(i)?.held ?? [])
        this.engine.reading(i, button, 0);

    this.players.get(i)?.held.clear();
    this.engine.takeOver(i, taken);
    this.read();
  }

  move(i, x, y) { this.engine.move(i, x, y); this.read(); }
  hold(i, button, on) {
    this.engine.reading(i, button, on ? 1 : 0);
    this.tell({ device: this.frame.devices[i].name, did: (on ? "holds " : "releases ") + button });
  }
  press(i, button) {
    const accepted = this.engine.dispatch(i, button);
    this.tell({ device: this.frame.devices[i].name, did: "presses " + button, accepted });
    return accepted;
  }

  /** POST /api/workspace. */
  execute(command) {
    const result = JSON.parse(this.module.adminExecute(this.workspace, command));

    if (result.status === 200 && result.changed)
      this.workspace = result.snapshot;

    delete result.snapshot;
    return result;
  }

  /**
   * POST /api/root. Pausing a game that runs only stops simulated time, of which the game knows nothing, and starting it again lets time
   * go on; while time stands the page is told that the game is paused. What needs the root paused, such as a new session from Prepare,
   * pauses it first, and then time goes on, so that devices hear of it. A session that never ran starts for real.
   */
  ask(form) {
    // A start or pause scheduled for later (`in`) goes to the root as it is.
    const fields = new URLSearchParams(form), op = fields.get("op"), runs = this.rootRuns === "1", now = !fields.has("in");
    const acknowledged = () => {
      const { status, body } = this.engine.askRoot("op=status");
      return this.seen(status, { ...JSON.parse(body), acknowledged: true });
    };

    if (runs && now && op === "pause" && !this.frozen) {
      this.frozen = true;
      return acknowledged();
    }

    if (runs && now && op === "start" && this.frozen) {
      this.frozen = false;
      return acknowledged();
    }

    if (runs && this.frozen && ["create", "provision", "install-package"].includes(op)) {
      const { observed } = JSON.parse(this.engine.askRoot("op=status").body);
      this.engine.askRoot(new URLSearchParams({ op: "pause", mac: observed.mac, session: observed.session, running: observed.running }).toString());
      this.rootRuns = "0";
      this.frozen = false;
    }

    // The page knows the root's game as paused while time stands.
    if (fields.has("running") && this.rootRuns !== undefined)
      fields.set("running", this.rootRuns);

    const { status, body } = this.engine.askRoot(fields.toString());

    if (op === "start" && status === 200 && this.startedAt === null)
      this.begin();

    return this.seen(status, JSON.parse(body));
  }

  /** The root's answer as the page sees it. */
  seen(status, reply) {
    if (reply.observed) {
      this.rootRuns = reply.observed.running;

      if (this.frozen)
        reply.observed.running = "0";
    }

    // Nobody is out of the root's hearing here.
    const on = new Set(this.frame.devices.filter(device => device.on).map(device => device.id));

    for (const device of reply.devices?.list ?? reply.devices ?? [])
      if (on.has(device.id))
        device.heard = 0;

    return { status, body: JSON.stringify(reply) };
  }

  /** What the page shows of it. */
  view() {
    const field = this.scenario.field ?? { width: 80, height: 60 };
    return {
      time: this.time, flowing: !this.frozen, problem: this.problem, session: this.session,
      devices: this.frame.devices.map((device, i) => ({
        id: device.id, index: i, name: device.name, className: device.className, deviceType: device.deviceType, on: device.on, shown: device.shown,
        // Why the game stopped on it by itself, as when its render threw.
        stopped: device.error ? device.problem || device.error : "",
        lit: device.lit ?? {}, device: device.device,
        state: device.on && device.classIndex !== null ? this.stateOf(device) : null,
        x: device.x / field.width, y: device.y / field.height, mobile: !!this.devices[i].player,
        player: this.devices[i].player ?? "", taken: !!device.taken, held: [...(this.players.get(i)?.held ?? [])],
        going: device.travelling ? this.objectives?.get(i)?.[device.objective] ?? "" : "",
        reader: device.reader, touching: this.devices[i].player ? this.touching(i)?.index ?? null : null,
        cards: this.devices[i].player ? this.cardsFor(i).map(card => ({ index: card.index, name: card.name,
          held: card.host !== null, host: card.host, state: this.stateOf(card) })) : [],
      })),
    };
  }

  dispose() { this.engine.delete(); }
}
