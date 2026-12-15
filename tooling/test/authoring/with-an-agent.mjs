import { spawn } from "node:child_process";
import { readFile, writeFile } from "node:fs/promises";
import { delimiter, dirname, join } from "node:path";
import { createInterface } from "node:readline";
import { journey, until } from "./journey.mjs";
import { answer, assert, build, file, line, menu, mode, open, play, problems, real, refusedSave, saved, says, simulated, typeAfter } from "./hands.mjs";

/**
 * An agent's client of the project's MCP server, started in the project's folder as its `.mcp.json` says, without a model: `tools`, the
 * names it was offered; `call(name, args)`, a tool's `{ value, refused }`, `value` parsed if it is JSON; `stop()`.
 */
async function agentIn(folder, env, command) {
  const { tet } = JSON.parse(await readFile(join(folder, ".mcp.json"), "utf8")).mcpServers;
  const child = spawn(tet.command, tet.args, { cwd: folder, env: { ...env, PATH: dirname(command) + delimiter + env.PATH }, stdio: ["pipe", "pipe", "inherit"] });
  const waiting = new Map();
  let last = 0;
  createInterface({ input: child.stdout }).on("line", (text) => {
    const { id, result, error } = JSON.parse(text);
    const one = waiting.get(id);
    waiting.delete(id);
    if (error) one?.reject(new Error(error.message));
    else one?.resolve(result);
  });
  const send = (message) => child.stdin.write(JSON.stringify({ jsonrpc: "2.0", ...message }) + "\n");
  const ask = (method, params) => new Promise((resolve, reject) => {
    waiting.set(++last, { resolve, reject });
    send({ id: last, method, params });
  });
  await ask("initialize", { protocolVersion: "2025-06-18", capabilities: {}, clientInfo: { name: "authoring-journey", version: "1" } });
  send({ method: "notifications/initialized" });
  const exit = new Promise((done) => child.on("exit", done));
  return {
    tools: (await ask("tools/list", {})).tools.map((tool) => tool.name),
    async call(name, args = {}) {
      // A journey never reaches a real root, though there is none here to reach.
      assert.ok(!/^real_|deploy/.test(name), name);
      const { content, isError } = await ask("tools/call", { name, arguments: args });
      const said = content[0].text;
      let value = said;
      try {
        value = JSON.parse(said);
      } catch {
        // A refusal's text, or a page of the manual.
      }
      return { value, refused: !!isError };
    },
    async stop() {
      child.kill("SIGTERM");
      await exit;
    },
  };
}

// An agent works in the folder while its author does (docs/tet.md#ai-agents): through the MCP server, in a session of its own, and, asked
// to, in the person's page.
await journey("with-an-agent", "An agent in the same folder", async (j) => {
  const at = (name) => join(j.folder, name);
  const onDisk = (name) => readFile(at(name), "utf8");
  const edit = async (name, from, to) => {
    const before = await onDisk(name);
    assert.ok(before.includes(from), `${name} has ${from}`);
    await writeFile(at(name), before.replace(from, to));
  };
  const shown = (name, { value, refused }) =>
    `${name}${refused ? " (refused)" : ""}\n${typeof value === "string" ? value : JSON.stringify(value, null, 2)}`.slice(0, 2500);
  const dot = (game, name) => game.locator(`#map-field .dot[aria-label^="${name}"]`);
  let studio, page, agent, address, watcher;

  try {
    await j.step("Both start in one folder", {
      goal: "Open my game, and start an agent in its folder.",
      expect: "The folder tells the agent what to do; the agent gets the tools of tet.",
    }, async ({ shot, text }) => {
      assert.equal(j.tet("init", "my-game").status, 0);
      studio = await j.serve("studio", "my-game");
      page = await j.page();
      await page.goto(studio.url);
      await page.locator("#play:enabled").waitFor();
      await mode(page, "Editor");
      await open(page, "game.ts");
      await says(page, "Saved to disk.");
      agent = await agentIn(j.folder, j.env, j.command);
      for (const name of ["read_project", "write_project", "build", "run_scenario", "docs", "simulator_run", "simulator_state"]) assert.ok(agent.tools.includes(name), name);
      text(".mcp.json", await onDisk(".mcp.json"));
      text("the tools the agent is offered", agent.tools.join("\n"));
      text("AGENTS.md, as the person may read it", (await onDisk("AGENTS.md")).slice(0, 1800));
      await shot(page, "my page, with the agent started");
    });

    await j.step("The agent changes a rule", {
      goal: "I asked the agent that each discovery counts five. I watch my page.",
      expect: "The agent's build passes; my page says that the files changed.",
    }, async ({ shot, text }) => {
      await edit("game.ts", "discoveries.add(1)", "discoveries.add(5)");
      const built = await agent.call("build");
      assert.equal(built.value.ok, true);
      text("the agent builds", shown("build", { ...built, value: { ...built.value, packageHex: "…" } }));
      const test = await agent.call("run_scenario");
      assert.equal(test.value.ok, false, "expectations.json still says 1");
      text("the agent runs the scenario", shown("run_scenario", { value: test.value.failures }));
      await says(page, "Files changed on disk.");
      await shot(page, "my page");
    });

    await j.step("The agent plays", {
      goal: "Know that the agent tries the game, while I read the rules.",
      expect: "The agent plays in a session of its own, and its answer says where I can watch; my page stays as it was.",
    }, async ({ shot, text }) => {
      const ran = await agent.call("simulator_run");
      assert.equal(ran.refused, false, JSON.stringify(ran.value));
      assert.deepEqual(ran.value.devices.map((d) => d.name), ["Root", "Red player", "Blue player"]);
      address = ran.value.session.address;
      assert.equal(ran.value.session.name, "agent");
      assert.notEqual(new URL(address).port, new URL(studio.url).port);
      text("the agent builds and runs", shown("simulator_run", { value: { ...ran.value, devices: "…" } }));
      assert.equal(await page.locator("#played").count(), 0);
      await page.locator("#main").waitFor();
      await shot(page, "my page says nothing of it");
    });

    await j.step("Watching the agent", {
      goal: "Open the address that the agent gave me, and see what it does.",
      expect: "The agent's game, marked as the agent's.",
    }, async ({ shot, text }) => {
      // How the app learns that the session has no real devices.
      j.allowed.push(/404 \(Not Found\).*\/admin\/index\.html$/);
      watcher = await j.tab(page.context());
      await watcher.goto(address);
      const game = simulated(watcher);
      await game.locator("#bar.running").waitFor({ timeout: 60_000 });
      await dot(game, "Blue player").waitFor();
      await watcher.locator("#session-mark").waitFor();
      assert.equal(await watcher.title(), "Tet · agent session");
      text("the two tabs are called", `${await page.title()}\n${await watcher.title()}`);
      text("pointing at the mark says", await watcher.locator("#session-mark").getAttribute("title"));
      await shot(watcher, "the agent's game");
      await agent.call("simulator_take_over", { device: "Blue player" });
      const pressed = await agent.call("simulator_press", { device: "Blue player", button: "discover" });
      assert.equal(pressed.value.accepted, true);
      await agent.call("simulator_move", { device: "Blue player", x: 40, y: 45 });
      await dot(game, "Blue player").click();
      await game.locator(".box.pinned", { hasText: "Blue player" }).locator("pre", { hasText: /"discoveries": [1-9]/ }).first().waitFor();
      await shot(watcher, "the agent took Blue player over, pressed and moved them");
    });

    await j.step("Playing along", {
      goal: "Show the agent what I mean: press a button in its game, and stop it.",
      expect: "The agent's log has my press; the pause of either is the other's too.",
    }, async ({ shot, text }) => {
      const game = simulated(watcher), box = game.locator(".box.pinned", { hasText: "Blue player" });
      const before = (await agent.call("simulator_state")).value.time;
      await box.getByRole("button", { name: "discover" }).click();
      const log = await until(async () => {
        const { value } = await agent.call("simulator_log", { since: Math.floor(before) });
        return /"press/.test(JSON.stringify(value)) && value;
      }, "my press in the agent's log");
      text("the agent reads the log", shown("simulator_log", { value: log }));
      await agent.call("simulator_pause");
      await game.locator("#bar:not(.running)").waitFor();
      await shot(watcher, "the agent paused it");
      await agent.call("simulator_resume");
      await game.locator("#bar.running").waitFor();
    });

    await j.step("My own game beside it", {
      goal: "Take the agent's rule into my page and play it myself.",
      expect: "Mine starts from the beginning, the agent's goes on; I can tell which is which.",
    }, async ({ shot }) => {
      await menu(page, "File", "Reload from disk");
      await line(page, "add(5)").waitFor();
      await says(page, "Saved to disk.");
      await play(page);
      await dot(simulated(page), "Blue player").waitFor();
      await shot(page, "mine");
      await shot(watcher, "the agent's");
      assert.equal(await page.locator("#session-mark").isVisible(), false);
      assert.equal((await agent.call("simulator_state")).value.devices.length, 3);
    });

    await j.step("The agent writes over an old copy", {
      goal: "I type in Studio while the agent holds the files as it read them before.",
      expect: "The agent is refused and told to read again; nothing of mine is lost.",
    }, async ({ shot, text }) => {
      const read = await agent.call("read_project");
      await mode(page, "Editor");
      await open(page, "game.ts");
      await typeAfter(page, "What the whole game shares", " MINE");
      await until(async () => (await onDisk("game.ts")).includes("MINE"), "Studio to save");
      await says(page, "Saved to disk.");
      const { project, revision } = read.value;
      project.files["game.ts"] = project.files["game.ts"].replace("add(5)", "add(7)");
      const refused = await agent.call("write_project", { project, revision });
      assert.equal(refused.refused, true);
      assert.match(refused.value, /Project changed on disk/);
      text("the agent writes", shown("write_project", refused));
      assert.match(await onDisk("game.ts"), /MINE/);
      await shot(page, "my page");
    });

    await j.step("Both at once", {
      goal: "The agent changes the rule while I am typing.",
      expect: "I see that the agent was there; neither is lost.",
    }, async ({ shot, text }) => {
      j.allowed.push(/409 \(Conflict\).*\/api\/tet\/(project|agent)$/);
      await edit("game.ts", "discoveries.add(5)", "discoveries.add(7)");
      await refusedSave(page, () => typeAfter(page, "MINE", " TOO"));
      await shot(page, "my page");
      // Asked to play in my page now, the agent is told that I have edits that are not saved.
      const refused = await agent.call("simulator_run", { session: "person" });
      assert.equal(refused.refused, true);
      assert.match(refused.value, /edits that are not on disk yet/);
      text("the agent wants to play in my page", shown("simulator_run, session: person", refused));
      const asked = answer(page, true);
      await menu(page, "File", "Reload from disk");
      text("Reload from disk asks", await asked);
      await line(page, "add(7)").waitFor();
      await says(page, "Saved to disk.");
    });

    await j.step("The agent plays in my page", {
      goal: "I asked the agent to show me in my own page. I am reading the rules meanwhile.",
      expect: "My page plays, and says that it was the agent.",
    }, async ({ shot, text }) => {
      await edit("game.ts", "discoveries.add(7)", "discoveries.add(9)");
      await shot(page, "before");
      const ran = await agent.call("simulator_run", { session: "person" });
      assert.equal(ran.refused, false, JSON.stringify(ran.value));
      assert.equal(ran.value.session.name, "person");
      text("the agent builds and runs", shown("simulator_run, session: person", { value: { ...ran.value, devices: "…" } }));
      await simulated(page).locator("#bar.running").waitFor();
      await dot(simulated(page), "Blue player").waitFor();
      // Today the page goes from the Editor to Play by itself, and names no agent.
      assert.equal(await page.locator("#mode-play").getAttribute("aria-checked"), "true");
      assert.equal(await page.getByText(/agent/i).filter({ visible: true }).count(), 0);
      await shot(page, "after");
      await mode(page, "Editor");
      await line(page, "add(9)").waitFor();
      await says(page, "Saved to disk.");
      await shot(page, "the Editor has the agent's text");
    });

    await j.step("The agent while I watch real devices", {
      goal: "My page is on real devices. The agent must not take them out of my sight unasked.",
      expect: "It is refused, until I tell it that it may.",
    }, async ({ shot, text }) => {
      j.allowed.push(/503 \(Service Unavailable\).*\/api\/root$/);
      await page.getByRole("button", { name: "Target" }).click();
      await page.getByRole("menuitemradio", { name: "Real devices" }).click();
      await mode(page, "Prepare");
      await real(page).locator("#bar-game").getByText("Not connected").waitFor();
      // Today the panel on the right, with the root, is closed: the page was loaded out of sight, without a width, as on a phone.
      assert.equal(await real(page).getByText("No device at the USB answers. Connect one.").isVisible(), false);
      const refused = await agent.call("simulator_run", { session: "person" });
      assert.equal(refused.refused, true);
      assert.match(refused.value, /real devices/);
      text("the agent wants to play in my page", shown("simulator_run, session: person", refused));
      await shot(page, "my page, as it was");
      const ran = await agent.call("simulator_run", { session: "person", switchTarget: true });
      assert.equal(ran.refused, false, JSON.stringify(ran.value));
      await simulated(page).locator("#bar.running").waitFor();
      assert.match(await page.locator("#target").getAttribute("title"), /Simulated devices/);
      await shot(page, "told that it may, the agent switched my page");
    });

    await j.step("The agent breaks the game", {
      goal: "Go on while the agent is in the middle of something.",
      expect: "The agent hears of its mistake; I can tell whose it is.",
    }, async ({ shot, text }) => {
      await mode(page, "Editor");
      await says(page, "Saved to disk.");
      await edit("game.ts", 'name: "player"', 'name: "player", colour: 3');
      const failed = await agent.call("simulator_run");
      assert.equal(failed.refused, true);
      assert.equal(failed.value.diagnostics[0].code, "TS2353");
      text("the agent, in its own session", shown("simulator_run", failed));
      await says(page, "Files changed on disk.");
      // My page builds what it shows, which is sound.
      assert.equal(await build(page), "built");
      await shot(page, "mine builds");
      await shot(watcher, "the agent's page, whose build failed");
      const mine = await agent.call("simulator_build", { session: "person" });
      assert.equal(mine.value.ok, false);
      await page.locator("#build-state[data-state=failed]").waitFor();
      assert.ok((await problems(page))[0].startsWith("ERROR"));
      await shot(page, "the agent built in my page");
      await edit("game.ts", ", colour: 3", "");
      assert.equal((await agent.call("simulator_build", { session: "person" })).value.ok, true);
      await shot(page, "mended by the agent");
    });

    await j.step("The Editor in the agent's page", {
      goal: "I am in the wrong tab, and edit there.",
      expect: "It is marked as the agent's also in the Editor; ▶ there plays the agent's game anew.",
    }, async ({ shot }) => {
      await mode(watcher, "Editor");
      await file(watcher, "game.ts").waitFor();
      if (/changed on disk/.test(await saved(watcher).innerText())) {
        watcher.once("dialog", (dialog) => dialog.accept());
        await menu(watcher, "File", "Reload from disk");
      }
      await line(watcher, "add(9)").waitFor();
      await says(watcher, "Saved to disk.");
      await shot(watcher, "the agent's page, Editor");
      await watcher.locator("#target").click();
      await shot(watcher, "its target");
      assert.equal(await watcher.getByRole("menuitemradio", { name: "Real devices" }).isDisabled(), true);
      await watcher.keyboard.press("Escape");
      await play(watcher);
      const { value } = await agent.call("simulator_state");
      assert.ok(value.time < 60, "a new game of the agent's");
    });

    await j.step("The agent is gone", {
      goal: "I closed the agent. Its tab is still open.",
      expect: "The tab says that the session ended; my own page goes on.",
    }, async ({ shot, text }) => {
      j.allowed.push(/ERR_CONNECTION_REFUSED/, /Failed to fetch/, /ERR_EMPTY_RESPONSE|ERR_CONNECTION_RESET/);
      await agent.stop();
      agent = null;
      await until(async () => !(await fetch(new URL(address).origin).catch(() => null)), "the session to stop");
      await until(async () => /^The agent's session has ended\.$/.test(await saved(watcher).textContent()), "its page to notice");
      await shot(watcher, "the agent's page");
      await mode(watcher, "Editor");
      await shot(watcher, "its Editor");
      await mode(page, "Editor");
      await says(page, "Saved to disk.");
      assert.equal(await build(page), "built");
      await studio.stop();
      agent = await agentIn(j.folder, j.env, j.command);
      const none = await agent.call("simulator_run", { session: "person" });
      assert.equal(none.refused, true);
      text("an agent that wants my page, with tet studio stopped", shown("simulator_run, session: person", none));
    });
  } finally {
    await agent?.stop();
  }
});
