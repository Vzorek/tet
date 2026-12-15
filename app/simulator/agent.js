// What an agent may do on the simulated devices, through the tet MCP server (docs/tet.md#agents-in-the-app): the simulator's page
// offers it as `tetSimulator.agent` (simulator.js). It asks the simulated game in its worker by `call`, as the page's own buttons do.

/**
 * `call(method, ...args)` asks the worker (worker.js); `view()` is the simulation as last seen, and `show(next)` shows a newer one;
 * `field` is the scenario's, in metres; `speed` gets and sets how fast time passes.
 */
export function simulatorAgent({ call, view, show, field = { width: 80, height: 60 }, speed }) {
  /** A device by its number, counted from 0 as in the scenario, or by its name. */
  function device(which) {
    const all = view().devices, found = typeof which === "number" ? all[which] : all.find(one => one.name === which || one.id === which);

    if (!found)
      throw new Error(`No device ${JSON.stringify(which)}; there are ${all.map(one => `${one.index} ${one.name}`).join(", ")}`);

    return found;
  }

  /** A simulated player's buttons and steps are theirs until taken over: an agent's action takes them over first. */
  async function mine(which) {
    const found = device(which);

    if (!found.on)
      throw new Error(`${found.name} is switched off; add it again first`);

    if (found.mobile && !found.taken)
      show(await call("takeOver", found.index, true));

    return found;
  }

  /** The root's answer to a form, or what it refused. */
  async function ask(form) {
    const { status, body } = await call("ask", form), answer = JSON.parse(body);

    if (status !== 200)
      throw new Error(answer.error ? answer.error + (answer.detail ? ": " + answer.detail : "") : `The root answered ${status}`);

    return answer;
  }

  /** A card as the simulation shows it: whether it lies on a reader, which, and its values. */
  const cardOf = index => {
    const card = view().devices.flatMap(one => one.cards ?? []).find(one => one.index === index), devices = view().devices;
    return { name: card.name, held: card.held, station: card.held ? devices[card.host]?.name ?? null : null, state: card.state };
  };
  const metres = one => ({ ...one, x: Math.round(one.x * field.width * 10) / 10, y: Math.round(one.y * field.height * 10) / 10 });
  const god = () => {
    const { time, flowing, problem, session, devices } = view();
    return { time, paused: !flowing, speed: speed(), problem, session, devices: devices.map(metres) };
  };

  return {
    /** The god view: every device, where it really is (in metres), its state and screen; or the root view, what the root knows. */
    async state({ view: seen = "god" } = {}) {
      show(await call("play", 0));
      return seen === "root" ? { time: view().time, root: await rootView(ask) } : god();
    },
    /** The event log: the simulator's in the god view, from second `since`; the root's encounters in the root view, after number `since`. */
    async log({ view: seen = "god", since = 0, limit = 200, trace = false } = {}) {
      if (seen === "root")
        return rootView(ask, { since, log: true });

      return call("log", since, limit, trace);
    },
    async press({ device: which, button }) {
      const found = await mine(which);
      return { accepted: await call("press", found.index, button) };
    },
    async hold({ device: which, button }) {
      await call("hold", (await mine(which)).index, button, true);
      return { held: button };
    },
    async release({ device: which, button }) {
      await call("hold", (await mine(which)).index, button, false);
      return { released: button };
    },
    /** A player holds one of their cards to `station`, by default the one they touch, for `input`: a visit (docs/cards.md). */
    async present({ device: which, card: name, station, input }) {
      const found = await mine(which), card = found.cards.find(one => one.name === name);

      if (!card)
        throw new Error(`${found.name} has no card called ${JSON.stringify(name)}; they have ${found.cards.map(one => one.name).join(", ") || "none"}`);

      const { presented, ...next } = await call("present", found.index, card.index, station, input);
      show(next);
      return { ...presented, card: cardOf(card.index) };
    },
    /** The card leaves the reader it lies on. */
    async withdraw({ card: name }) {
      const card = view().devices.flatMap(one => one.cards ?? []).find(one => one.name === name);

      if (!card)
        throw new Error(`No player has a card called ${JSON.stringify(name)}`);

      show(await call("withdraw", card.index));
      return cardOf(card.index);
    },
    async move({ device: which, x, y }) {
      const found = await mine(which);
      show(await call("move", found.index, x / field.width, y / field.height));
      return metres(device(found.index));
    },
    /** Takes a simulated player over, so that only the agent plays them, or gives them back. */
    async takeOver({ device: which, taken = true }) {
      show(await call("takeOver", device(which).index, taken));
      return metres(device(which));
    },
    /** Switches a device of the simulation on, one that is off or joins later; its player begins to walk. */
    async add({ device: which }) {
      const found = device(which);

      if (found.on)
        throw new Error(`${found.name} plays already`);

      show(await call("power", found.index, true));
      return metres(device(found.index));
    },
    /** Switches a device off: it leaves the game, as one does at its `leavesAt`. */
    async remove({ device: which }) {
      show(await call("power", device(which).index, false));
      return metres(device(which));
    },
    async speed({ speed: next }) {
      if (!(next > 0 && next <= 20))
        throw new Error("The speed is above 0, and at most 20");

      speed(next);
      return { speed: next };
    },
    /** Pauses the game, as the page's pause does: time stands. */
    async pause() {
      await ask("op=pause");
      show(await call("play", 0));
      return god();
    },
    async resume() {
      await ask("op=start");
      show(await call("play", 0));
      return god();
    },
    /** Lets `seconds` pass while the game is paused. */
    async step({ seconds = 1 } = {}) {
      if (view().flowing)
        throw new Error("Time runs: pause it first");

      if (!(seconds >= 1 && seconds <= 600))
        throw new Error("Step from 1 to 600 seconds");

      for (let i = 0; i < Math.floor(seconds); ++i)
        show(await call("step"));

      return god();
    },
  };
}

/**
 * What the root knows, by `ask(form)`, which gives its answer or throws: its status and devices, and with a full root its live view,
 * shared values and parameters; what it refuses is left out, with why. With `log`, the encounters after number `since` instead.
 * The same as `rootView` in tooling/src/agent.mjs, for the root of `tet studio`.
 */
export async function rootView(ask, { since = 0, log = false } = {}) {
  const out = {}, refused = {};

  for (const op of log ? ["status", "live"] : ["status", "devices", "live", "shared", "params"]) {
    try {
      const answer = await ask(new URLSearchParams(op === "live" ? { op, since: String(since) } : { op }).toString());

      if (op === "status")
        out.observed = answer.observed;
      else if (op === "live") {
        const { observed: _, encounters, ...live } = answer;
        Object.assign(out, log ? { encounters } : { live, encounters: encounters && { oldest: encounters.oldest, newest: encounters.newest } });
      } else
        out[op] = answer[op];
    } catch (error) {
      refused[op] = String(error.message ?? error);
    }
  }

  if (Object.keys(refused).length)
    out.refused = refused;

  return out;
}
