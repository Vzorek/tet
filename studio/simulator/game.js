// One simulated game: the Wasm engine, the simulated players' movement, and what the admin's page asks of a service and
// its root. It runs in a worker (worker.js) and in Node's tests. See docs/tutorial.md.

const stepMs = 100;

/** The buttons of each device class, from the game's device adapters: those held and those pressed. */
export function buttonsOf(files) {
  const out = {};

  for (const text of Object.values(files)) {
    const name = /defineAdapter<typeof (\w+)>/.exec(text)?.[1];

    if (!name)
      continue;

    const held = [...text.matchAll(/\.read\(\s*["'`]([^"'`]+)/g)].map(match => match[1]);
    out[name] = { held: [...new Set(held)], pressed: keys(text, /\bon:\s*\{/.exec(text)) };
  }

  return out;
}

/** The keys of the object that `start` found the beginning of. */
function keys(text, start) {
  const out = [];
  let depth = 0, due = true;

  for (let i = start ? start.index + start[0].length : text.length; i < text.length && depth >= 0; ++i) {
    const key = due && /^(\w+|"[^"]+"|'[^']+')/.exec(text.slice(i));

    if (key) {
      out.push(key[1].replace(/["']/g, ""));
      due = false;
    }

    if (text[i] === "," && depth === 0)
      due = true;

    depth += "{[(".includes(text[i]) ? 1 : "}])".includes(text[i]) ? -1 : 0;
  }

  return out;
}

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

export class SimulatedGame {
  /**
   * `game` is `{hex, names, name, scenario, players, buttons?, lines?}`: `players` is the default export of players.ts,
   * `buttons` what `buttonsOf` gives, and `lines` the line of players.ts of each of the lines that run.
   */
  constructor(module, game) {
    this.module = module;
    this.game = game;
    this.scenario = game.scenario;
    this.devices = game.scenario.devices;
    this.engine = new module.TetSimulator(game.hex, JSON.stringify({ ...game.scenario, admin: true,
      devices: this.devices.map(device => ({ ...device, on: !device.joinsAt })) }));
    this.workspace = "";
    this.names = fieldNames(game.names);
    this.valuesOf = valuesOf(game.names);
    this.due = [];       // What simulated players do, done between steps: the engine is busy while it calls them.
    this.players = new Map();
    // The cards as the engine lists them: the loose ones, then each device's.
    this.cardsOf = [...(game.scenario.cards ?? []), ...this.devices.flatMap(device => device.cards ?? [])];
    this.holders = new Map(); // By card, the player who holds it to a reader.
    this.problem = "";
    this.startedAt = null;
    this.read();
  }

  /** The admin's own way from a setup to a paused game on the root, then the time devices take to join. */
  prepare() {
    const pairs = values => Object.entries(values ?? {}).map(([key, value]) => `${key}=${value}`);
    // A device with a persistent name has its row by that name, whose values may come from it (docs/setups.md).
    const rows = this.devices.filter(device => device.device !== false).map(device =>
      [device.identifier ? `name=${device.identifier}` : this.frame.devices[this.devices.indexOf(device)].id,
        ...pairs(device.values)].join(" "));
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

    ({ state } = workspace({ op: "save-setup", revision: state.revision, id: "", name, game: list.name,
      info: Object.entries(this.scenario.values ?? {}).map(([key, value]) => `${key}=${value}`).join(" "),
      assignments: rows.filter(row => row.includes("=")).join("\n"), cards: cards.join("\n") }));
    ({ state } = workspace({ op: "create-session", revision: state.revision, name, seed: 1, setup: state.setups[0].id }));
    const { artifact } = workspace({ op: "export-session-setup", id: state.sessions[0].id, revision: state.revision });
    const { object } = root({ op: "upload", ...observed(), artifact });
    const { runtime } = root({ op: "create", ...observed(), setup: object.slice(-4) });
    workspace({ op: "record-session", revision: state.revision, id: state.sessions[0].id, session: runtime.id,
      game: runtime.game, content: runtime.content, root: runtime.root });

    const { mac, session } = observed();
    this.session = `${mac}/${session}`;

    for (let waited = 0; waited < 20000 && this.frame.devices.some(d => d.on && d.device && d.status !== "Loaded"); waited += stepMs)
      this.step();

    const failed = this.frame.devices.find(device => device.problem);

    if (failed)
      throw new Error(`${failed.name}: ${failed.problem}`);

    // The root has heard everyone once, so that the page shows them all.
    for (let i = 0; i < 30; ++i)
      this.step();
  }

  start() {
    this.engine.command("start");
    this.startedAt = this.frame.timeMs;
    this.devices.forEach((device, i) => { if (!device.joinsAt) this.walk(i); });
    this.running = true;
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
    this.devices.forEach((device, i) => {
      const now = at => at !== undefined && this.startedAt !== null && before < at && this.time >= at;

      if (now(device.joinsAt)) {
        this.engine.power(i, true);
        this.walk(i);
      }

      if (now(device.leavesAt))
        this.engine.power(i, false);
    });
    this.keep();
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
  present(i, name, station, input = "tap") {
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
    return result;
  }

  /** Card `index` leaves the reader it lies on. */
  withdraw(index) {
    this.engine.withdraw(index);
    this.holders.delete(index);
    this.read();
  }

  /** A card stays on its reader while whoever holds it there is at touch distance. */
  keep() {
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

  /** Everyone remembers what the devices near them show. */
  look() {
    const near = this.scenario.near ?? 10;

    for (const [i, player] of this.players) {
      const me = this.frame.devices[i];

      for (const device of this.frame.devices)
        if (device.on && Math.hypot(device.x - me.x, device.y - me.y) <= near)
          player.seen.set(device.name, device.shown ?? "");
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
      return { position: n ? this.position(its.position, i) : this.devices[i],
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
    const buttons = game.game.buttons && (game.game.buttons[its] ?? { held: [], pressed: [] });
    const act = what => game.due.push(() => { if (!mine().taken && mine().on) what(); });
    const set = (button, on) => {
      held[on ? "add" : "delete"](button);
      act(() => game.engine.reading(i, button, on ? 1 : 0));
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
        press: button => { one(button, "press", buttons?.pressed); act(() => game.engine.dispatch(i, button)); },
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
  hold(i, button, on) { this.engine.reading(i, button, on ? 1 : 0); }
  press(i, button) { return this.engine.dispatch(i, button); }

  /** POST /api/workspace. */
  execute(command) {
    const result = JSON.parse(this.module.adminExecute(this.workspace, command));

    if (result.status === 200 && result.changed)
      this.workspace = result.snapshot;

    delete result.snapshot;
    return result;
  }

  /**
   * POST /api/root. Pausing and starting only stop and go on with simulated time, of which the game knows nothing, so
   * neither changes it. While time stands the page is told that the game is paused.
   */
  ask(form) {
    const fields = new URLSearchParams(form), op = fields.get("op");
    const begun = this.startedAt !== null, starting = op === "start" || op === "pause";

    if (begun && starting)
      this.running = op === "start";

    if (begun && !starting && fields.has("running"))
      fields.set("running", this.rootRuns);

    const { status, body } = this.engine.askRoot(begun && starting ? "op=status" : fields.toString());

    if (!begun)
      return { status, body };

    const reply = JSON.parse(body);

    if (starting)
      reply.acknowledged = true;

    if (reply.observed) {
      this.rootRuns = reply.observed.running;

      if (!this.running)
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
      time: this.time, running: !!this.running, problem: this.problem, session: this.session,
      devices: this.frame.devices.map((device, i) => ({
        id: device.id, index: i, name: device.name, className: device.className, on: device.on, shown: device.shown,
        device: device.device,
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
