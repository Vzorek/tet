import { McpServer } from "@modelcontextprotocol/sdk/server/mcp.js";
import { StdioServerTransport } from "@modelcontextprotocol/sdk/server/stdio.js";
import { z } from "zod";
import { runProject } from "./operations.mjs";
import { docsPage } from "./docs.mjs";
import { report } from "./report.mjs";
import { rootView, sessionsOf, studioOf } from "./agent.mjs";
export async function startMcp(workspace) {
  const server = new McpServer({ name: "tet", version: "0.1.0" });
  let queue = Promise.resolve();
  function tool(name, description, schema, fn) {
    server.registerTool(name, { description, inputSchema: schema }, (args) => {
      const task = queue
        .catch(() => {})
        .then(async () => {
          try {
            const result = await fn(args);
            return {
              content: [{ type: "text", text: JSON.stringify(result) }],
              isError: result?.ok === false,
            };
          } catch (e) {
            return {
              content: [{ type: "text", text: String(e.message ?? e) }],
              isError: true,
            };
          }
        });
      queue = task;
      return task;
    });
  }
  tool(
    "read_project",
    "Read the bound TET workspace and its revision. Files are relative paths; no access outside this workspace.",
    {},
    () => workspace.read(),
  );
  tool(
    "write_project",
    "Replace project files using the revision from read_project. Refuses concurrent edits.",
    {
      revision: z.string(),
      project: z.object({
        version: z.literal(1),
        name: z.string(),
        active: z.string(),
        files: z.record(z.string(), z.string()),
        directories: z.array(z.string()).optional(),
      }),
    },
    ({ project, revision }) => workspace.save(project, revision),
  );
  tool(
    "build",
    "Compile and verify the current game and its setup files (setup.ts, setups/*.ts). Returns diagnostics, package hex and the setups as the admin page loads them.",
    {},
    async () => {
      const r = await runProject((await workspace.read()).project);
      return {
        ...r,
        packageBytes: undefined,
        packageHex: r.packageBytes
          ? Buffer.from(r.packageBytes).toString("hex")
          : undefined,
      };
    },
  );
  tool(
    "run_scenario",
    "Build the current source and run scenario.json through the real runtime. Simulated players do not play. Returns whether each action was accepted, what changed on the screens and when, and the devices at the end.",
    {},
    async () => {
      // The report has no trace, so none is kept.
      const r = await runProject((await workspace.read()).project, {
        simulate: true,
        trace: false,
      });
      return report(r);
    },
  );
  server.registerTool(
    "docs",
    {
      description:
        "The manual of TET: the index, or one page, such as rules, state, screens or errors. Read rules before writing a game.",
      inputSchema: { page: z.string().optional() },
    },
    async ({ page }) => {
      try {
        return { content: [{ type: "text", text: await docsPage(page) }] };
      } catch (e) {
        return {
          content: [{ type: "text", text: String(e.message ?? e) }],
          isError: true,
        };
      }
    },
  );
  // The agent sessions that this started stop with it (docs/tet.md#agents-in-the-app).
  const sessions = sessionsOf(workspace.root);
  process.once("exit", () => sessions.close());
  for (const signal of ["SIGINT", "SIGTERM", "SIGHUP"])
    process.once(signal, () => {
      sessions.close();
      process.exit(0);
    });
  simulatorTools(tool, sessions);
  realTools(tool, studioOf(workspace.root));
  await server.connect(new StdioServerTransport());
  return server;
}

const device = z
  .union([z.number().int().min(0), z.string()])
  .describe("The device: its number, counted from 0 as in scenario.json, or its name");
const view = z
  .enum(["god", "root"])
  .optional()
  .describe("god (default): everything the simulator knows; root: only what the root knows");
const simulated =
  "On the agent's own session: simulated devices that play a game of their own, apart from the person's tet studio, on a port of their own; it starts on first use, and session.address in the result is its page, where the person can watch and play along.";
const session = z
  .union([z.number().int().min(1).max(65535), z.string()])
  .optional()
  .describe("Another session: an agent session's name (one that does not run is started), or the port of one that runs; or \"person\" (or its port), the simulation in the person's own page of tet studio, only when the person asked for it.");

/// The tools on the simulated devices: each is a request to an agent session's game (docs/tet.md#agents-in-the-app), with the session's
/// name and address in its result.
function simulatorTools(registered, sessions) {
  const tool = (name, description, schema, fn) => registered(name, description, { ...schema, session }, fn);
  const ask = async ({ session: which, ...args }, method) => {
    const found = await sessions.session(which);
    const result = await sessions.ask(found, method, args);
    const where = { name: found.name, address: found.url };
    return result && typeof result === "object" && !Array.isArray(result) ? { ...result, session: where } : { result, session: where };
  };
  const page = (method) => (args) => ask(args, method);
  tool(
    "simulator_build",
    `${simulated} Build, as the hammer does: the app takes the files on disk and builds them. Returns ok and the diagnostics.`,
    {},
    page("build"),
  );
  tool(
    "simulator_run",
    `${simulated} Build and run (▶): builds the files on disk and plays a new simulation of the game in the session, with its simulated players. Returns its state. In the person's session, it is refused while their page shows real devices, unless switchTarget: true, which switches it to simulated devices: pass it only when the person asked for that.`,
    {
      switchTarget: z
        .boolean()
        .optional()
        .describe("In the person's session: true switches their page from real devices to simulated ones, leaving the real game out of their sight. Only when the person asked."),
    },
    page("run"),
  );
  tool(
    "simulator_state",
    `${simulated} The simulation's state: the time, whether it is paused, its speed, and each device with its screen (shown), its state, and where it stands, in metres; or, in the root view, what the root knows.`,
    { view },
    page("state"),
  );
  tool(
    "simulator_log",
    `${simulated} The event log. God view: what changed on each device (on, shown, state, status, error, problem), every press, hold and release, and every card held to a reader or taken away, from second \`since\` of the game, at most \`limit\`; with \`trace\`, also the engine's radio and movement log. Root view: the root's encounters after number \`since\`.`,
    {
      view,
      since: z.number().min(0).optional(),
      limit: z.number().int().min(1).max(2000).optional(),
      trace: z.boolean().optional(),
    },
    page("log"),
  );
  tool(
    "simulator_add_device",
    `${simulated} Adds a device. Given \`device\`, one of the simulation that is off, or joins later, is switched on now. Given \`name\`, \`className\`, \`x\`, \`y\` (and \`player\`, a kind from players.ts, and \`values\`), a new device: the simulation is played again from the start with it; scenario.json stays as it is.`,
    {
      device: device.optional(),
      name: z.string().optional(),
      className: z.string().optional(),
      x: z.number().optional(),
      y: z.number().optional(),
      player: z.string().optional(),
      values: z.record(z.string(), z.number()).optional(),
    },
    (args) => {
      if (args.device === undefined && (args.name === undefined || args.className === undefined || args.x === undefined || args.y === undefined))
        throw Error("Give device, or name, className, x and y");
      return ask(args, "add");
    },
  );
  tool(
    "simulator_remove_device",
    `${simulated} Switches a device off: it leaves the game, as at its leavesAt. simulator_add_device with it switches it on again.`,
    { device },
    page("remove"),
  );
  const button = { device, button: z.string() };
  const takes = " A simulated player's device is taken over first: the player stops playing it (simulator_take_over gives it back).";
  tool("simulator_press", `${simulated} Presses a button of a device. Returns whether it was accepted.${takes}`, button, page("press"));
  tool("simulator_hold", `${simulated} Holds a button of a device down, until simulator_release.${takes}`, button, page("hold"));
  tool("simulator_release", `${simulated} Releases a button that is held.${takes}`, button, page("release"));
  tool(
    "simulator_present_card",
    `${simulated} A player holds one of their cards (or a loose one) to a station with a card reader: a visit. \`station\` is a device's name, by default the one the player touches; the player must be at touch distance (simulator_move). \`input\` is the visit's input, none by default, as on a real box. The card stays there until simulator_withdraw_card or the player walks away; holding it there again is one more visit. Returns the outcome, what was applied and refused, and the card.${takes}`,
    {
      device,
      card: z.string().describe("The card's name, as in scenario.json"),
      station: z.string().optional(),
      input: z.string().optional(),
    },
    page("present"),
  );
  tool(
    "simulator_withdraw_card",
    `${simulated} Takes a card away from the reader it lies on. Returns the card.`,
    { card: z.string().describe("The card's name, as in scenario.json") },
    page("withdraw"),
  );
  tool(
    "simulator_move",
    `${simulated} Moves a device to x, y, in metres on the field.${takes}`,
    { device, x: z.number(), y: z.number() },
    page("move"),
  );
  tool(
    "simulator_take_over",
    `${simulated} Takes a simulated player over (taken: true, the default), so that their player no longer walks or presses, or gives them back (taken: false).`,
    { device, taken: z.boolean().optional() },
    page("takeOver"),
  );
  tool(
    "simulator_speed",
    `${simulated} How fast time passes: 1 is real time, up to 20.`,
    { speed: z.number() },
    page("speed"),
  );
  tool("simulator_pause", `${simulated} Pauses the game, as the page's pause: time stands.`, {}, page("pause"));
  tool("simulator_resume", `${simulated} Starts the paused game again: time goes on.`, {}, page("resume"));
  tool(
    "simulator_step",
    `${simulated} Lets seconds pass (1 by default, up to 600) while the game is paused. Returns the state.`,
    { seconds: z.number().int().min(1).max(600).optional() },
    page("step"),
  );
}

/// The tools on a real game: the root of the person's tet studio or tet root, as the admin page reaches it.
function realTools(tool, studio) {
  const real =
    "On the real game: the root of the person's tet studio or tet root for this project (the device at its USB, or this computer with that device as its gateway).";
  tool(
    "real_state",
    `${real} Reads what the root knows: its status, its devices, and with a full root its live view, shared values and parameters. With log, the root's encounters after number since instead. Reads only; changes nothing.`,
    { log: z.boolean().optional(), since: z.number().int().min(0).optional() },
    ({ log, since }) => rootView((form) => studio.root(form), { log, since }),
  );
  tool(
    "real_correct",
    `${real} CHANGES A LIVE GAME that people play. Use it only when the person asked for this correction, and pass confirm: true. One of the root's corrections, as on the admin page: values (set values of a device: device is its MAC, values maps a value's code, or code.key, to a number), shared (set or add to a shared value: change, slot, amount, after, the change it follows), conflict (apply or dismiss a conflict: answer, device, time).`,
    {
      confirm: z.literal(true).describe("true: the person asked for this change of their live game"),
      kind: z.enum(["values", "shared", "conflict"]),
      device: z.string().optional(),
      values: z.record(z.string(), z.number().int().min(0)).optional(),
      change: z.enum(["set", "add"]).optional(),
      slot: z.number().int().min(0).max(255).optional(),
      amount: z.number().int().optional(),
      after: z.string().optional(),
      answer: z.enum(["apply", "dismiss"]).optional(),
      time: z.number().int().min(0).optional(),
    },
    async ({ confirm, kind, ...args }) => {
      if (confirm !== true) throw Error("A correction changes a live game: pass confirm: true, and only when the person asked for it");
      const need = (...keys) => {
        const missing = keys.filter((key) => args[key] === undefined);
        if (missing.length) throw Error(`A correction of ${kind} needs ${missing.join(", ")}`);
      };
      let fields;
      if (kind === "values") {
        need("device", "values");
        fields = { op: "correct", device: args.device.replaceAll(":", ""), values: Object.entries(args.values).map(([code, value]) => `${code}-${value}`).join("_") };
      } else if (kind === "shared") {
        need("change", "slot", "amount", "after");
        fields = { op: "share", change: args.change, value: String(args.slot), amount: String(args.amount), after: args.after };
      } else {
        need("answer", "device", "time");
        fields = { op: "conflict", answer: args.answer, device: args.device.replaceAll(":", ""), time: String(args.time) };
      }
      const { observed } = await studio.root("op=status");
      const said = await studio.root(new URLSearchParams({ op: fields.op, mac: observed.mac, session: observed.session, running: observed.running, ...fields }).toString());
      return { ...said, done: fields.op };
    },
  );
}
