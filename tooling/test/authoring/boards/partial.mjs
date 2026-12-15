// A game from the admin page alone, with a semaphore as a partial root (devices/README.md#from-the-browser): flag-race of ts/games, installed from the file that `tet build`
// made, its setup loaded from a file. Shorter than full.mjs, which plays what both kinds of root have in common.
import { mkdtemp, readFile, readdir, rm, writeFile } from "node:fs/promises";
import { join, resolve } from "node:path";
import { assert, claimed, consoles, healthy, Organizer, part, project, until } from "./parts.mjs";

const flagRace = resolve(import.meta.dirname, "../../../../ts/games/flag-race");
/** How a device of each type picks the flag up, and scores, as the game's adapters have it. */
const pick = { semaphore: "light", "logic-v2.0": "left_enter_pressed", "logic-v2.1": "left_enter_pressed", robodeck: "boot" };
const score = { semaphore: "tap", "logic-v2.0": "right_enter_pressed", "logic-v2.1": "right_enter_pressed", robodeck: "up_pressed" };

await part("boards-partial", "A game from the admin page, with a semaphore as a partial root", async (j, bench) => {
  const boards = await claimed(j, bench, ["semaphore", "semaphore", "semaphore"], ["logic-v2.1", "logic-v2.0", "robodeck"]);
  const [root, ...players] = boards, [fox] = players;
  let page, organizer;

  await j.step("The example game, on my computer", {
    goal: "Take the flag race from the examples, and tell it who plays for whom.",
    expect: "It builds, and makes the files that the admin page takes.",
  }, async ({ text }) => {
    const game = await mkdtemp(join(j.base, "flag-race-"));
    for (const file of await readdir(flagRace)) {
      if (!/\.(ts|json)$/.test(file) || /^(tsconfig|setup)/.test(file)) continue;
      await writeFile(join(game, file), (await readFile(join(flagRace, file), "utf8")).replace('"../authoring.js"', '"./authoring.js"'));
    }
    const built = await project(j, `import { createSetup } from "./authoring.js";
import * as rules from "./game.js";

const setup = createSetup(rules, { number: 1, name: "Foxes and owls" });
setup.setParams({ teamNames: ["Foxes", "Owls"] });

const player = setup.materialize(rules.player);
${players.map((board, i) => `player.linkByMac("${board.mac}", { team: "${i % 2 ? "Owls" : "Foxes"}" });`).join("\n")}

export default setup;
`, game);
    await rm(game, { recursive: true });
    text("tet build", built.stdout + built.stderr);
    text("What it made", (await readdir(join(j.folder, ".tet"), { recursive: true })).join("\n"));
  });

  await j.step("A semaphore is the root", {
    goal: "Run the game on a computer without an editor, with the semaphore at its USB as the root.",
    expect: "The page opens in Prepare and shows the board; one question makes it the root.",
  }, async ({ shot, text }) => {
    j.root = await j.serve("root", "my-game", "--port", root.pty);
    text("tet root", j.root.output());
    page = await j.page();
    page.setDefaultTimeout(60_000);
    organizer = new Organizer(page);
    await page.goto(j.root.url);
    await page.locator("body[data-ready]").waitFor();
    await page.locator("#root-device strong", { hasText: root.mac }).waitFor();
    await page.locator("#root-use").getByRole("radio", { name: "Use as root", exact: true }).click();
    await organizer.agree("root", "Make it the root");
    await page.locator("#root-use [aria-checked=true]").filter({ hasText: "Use as root" }).waitFor();
    assert.equal((await root.status()).root, "1");
    await shot(page, "The semaphore is the root");
  });

  await j.step("The game and its setup go to the root", {
    goal: "Install the game from its file, load the setup, and make it ready.",
    expect: "Each is one press and says that it is done; the devices join by themselves.",
  }, async ({ shot, text }) => {
    await page.locator("#package-file").setInputFiles(join(j.folder, ".tet/game.tet"));
    await page.getByRole("button", { name: "Install on the root" }).click();
    await organizer.agree("nstall", "Install");
    await page.locator("#game-catalog .row").first().waitFor();
    await shot(page, "The game is on the root");
    const [chosen] = await Promise.all([page.waitForEvent("filechooser"), (async () => {
      await page.locator("#game-more").click();
      await page.getByText("Load a setup file").click();
    })()]);
    await chosen.setFiles(join(j.folder, ".tet/setups", (await readdir(join(j.folder, ".tet/setups")))[0]));
    await page.locator("#setup-form").waitFor();
    await shot(page, "The setup, in the form");
    await page.getByRole("button", { name: "Save setup" }).click();
    await page.locator("#setup-list").getByRole("button", { name: "Make ready" }).first().click();
    for (const board of players) await until(async () => (await board.status()).setup === "0001", `${board.name} to join`, 120_000);
    await shot(page, "Made ready, and the devices know the setup");
    text("Each console", consoles(boards));
  });

  await j.step("The race", {
    goal: "Start, pick up the flag, score, and win.",
    expect: "The first to claim with 10 points wins, and every device says so.",
  }, async ({ shot, text }) => {
    await organizer.toPlay();
    await organizer.tool("play").click();
    text("What it asks", await organizer.agree("tart", "Start"));
    await organizer.running();
    for (const board of players) await until(async () => (await board.status()).running === "1", `${board.name} to start`);
    // A carrier near the one who scores: each is the other's, as both lie on the bench.
    const carrier = players[1];
    await until(() => carrier.press(pick[carrier.type]), `${carrier.name} to pick the flag up`);
    for (let i = 0; i < 10; ++i) await until(() => fox.press(score[fox.type]), `${fox.name} to score`, 30_000);
    await until(() => fox.press(pick[fox.type]), `${fox.name} to pick the flag up`);
    await until(async () => { await fox.press(pick[fox.type]); return Number((await fox.state()).finished) === 1; }, `${fox.name} to win`);
    for (const board of players) {
      const state = await until(async () => { const now = await board.state(); return Number(now.finished) === 1 && now; }, `${board.name} to hear who won`);
      assert.equal(Number(state.winner), 0, `${board.name}: the foxes won`);
    }
    text("Each console's state", (await Promise.all(players.map(async (board) => `${board.name}: ${JSON.stringify(await board.state())}`))).join("\n"));
    await shot(page, "The page, of a partial root");
  });

  await j.step("The root loses its power", {
    goal: "The root restarts after the win.",
    expect: "The game is paused and goes on after Start, with everything as it was; a player that restarts too keeps its own.",
  }, async ({ shot, text }) => {
    const { session } = await root.status();
    await root.reset();
    await organizer.paused();
    await until(async () => { const now = await root.status(); return now.root === "1" && now.session === session; }, "the root to have its game again");
    await shot(page, "Paused by itself");
    await organizer.tool("play").click();
    await organizer.agree("esume", "Resume");
    await organizer.running();
    const before = await fox.state();
    await fox.reset();
    const after = await until(async () => { const now = await fox.state(); return Number(now.finished) === 1 && now; }, `${fox.name} to go on`);
    assert.deepEqual(after, before);
    text(`${fox.name} before and after its reset`, `${JSON.stringify(before)}\n${JSON.stringify(after)}`);
    await organizer.tool("play").click();
    await organizer.agree("ause", "Pause");
    await organizer.paused();
    for (const board of players) await until(async () => (await board.status()).running === "0", `${board.name} to pause`);
    await shot(page, "The end");
  });

  await healthy(j, bench);
});
