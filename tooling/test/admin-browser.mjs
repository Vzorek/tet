// The root of the admin page that `tet studio` serves (docs/admin.md#the-root), in Chromium, on simulated boards: the
// device at the USB with its switch, nothing asked as the page opens, its role changed only once the organizer has
// agreed (as the root, the gateway, and the gateway that plays), the next device plugged in in its place, and a root that is unplugged waited for, or given up. Then Build and run, 40 times, each with a changed setup, on this computer as
// the root: the workspace does not fill up (docs/app.md#build-and-run). Then ▶ in the app on real devices, and again after the game changed:
// the build takes the next revision, which game.build.json then says, and the root plays it; a device's value shows by its name. Then the lasting
// timeline events underway (docs/admin.md#schedule), on this computer as the root: one made a minute longer, one ended, and the
// root's refusal of one that ended meanwhile.
import assert from "node:assert/strict";
import { mkdtemp, readFile, rm, writeFile } from "node:fs/promises";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { Workspace, initProject } from "../src/workspace.mjs";
import { serve } from "../src/server.mjs";
import { runProject } from "../src/operations.mjs";
import { Board, serial } from "./boards.mjs";
import { command } from "../../studio/test/menu.mjs";
const { chromium } = await import(process.env.PLAYWRIGHT_MODULE || "playwright");
/// Waits until `done` holds, for up to `ms`.
async function until(done, ms = 10000) {
  for (const end = Date.now() + ms; !done(); await new Promise((resolve) => setTimeout(resolve, 100)))
    if (Date.now() > end) assert.fail("Not in time");
}
const base = await mkdtemp(join(tmpdir(), "tet-admin-browser-"));
const root = join(base, "game");
await initProject(root);
const boards = { "/simulated/a": new Board("0a0000000001") };
const host = await serve(new Workspace(root), { serial: serial(boards) });
const browser = await chromium.launch({ headless: true, executablePath: process.env.CHROMIUM_PATH });
const errors = [];
try {
  const page = await browser.newPage();
  page.on("pageerror", (e) => errors.push(e.message));
  await page.goto(host.admin + "#prepare");
  await page.locator("body[data-ready]").waitFor();
  const device = page.locator("#root-device");
  await device.locator("strong", { hasText: "0a0000000001" }).waitFor();
  assert.match(await device.textContent(), /Ordinary device · \/simulated\/a/);
  const uses = page.locator("#root-use [role=radio]");
  assert.deepEqual(
    (await uses.allTextContents()).map((text) => text.trim()),
    ["Use as root", "Use as gateway: this computer is the root",
      "Use as gateway and play: this computer is the root, and the device plays too"],
  );
  assert.equal(await page.locator("#root-use [aria-checked=true]").count(), 0);
  assert.equal(boards["/simulated/a"].heard.filter((line) => line !== "status").length, 0);

  // As the root, the ordinary device asks what it loses; declined, nothing changes.
  const asking = page.locator(".ask[role=alertdialog]");
  await uses.nth(0).click();
  await asking.waitFor();
  assert.match(await asking.textContent(), /A game it ran as the root before is gone/);
  await asking.getByRole("button", { name: "Cancel" }).click();
  assert.equal((await host.root.device()).use, null);

  // Agreed, it is the root, and the switch says so.
  await uses.nth(0).click();
  await asking.getByRole("button", { name: "Make it the root" }).click();
  await page.locator('#root-use [aria-checked=true]:has-text("Use as root")').waitFor({ timeout: 15000 });
  assert.ok(boards["/simulated/a"].heard.includes("root 1 now"));

  // As the gateway: what it loses is asked, and this computer is then the root.
  boards["/simulated/a"].root = 0;
  await uses.nth(1).click();
  await asking.waitFor();
  assert.match(await asking.textContent(), /becomes the radio of the root on this computer/);
  await asking.getByRole("button", { name: "Make it the gateway" }).click();
  await page.locator('#root-use [aria-checked=true]:has-text("Use as gateway")').waitFor({ timeout: 15000 });
  assert.ok(boards["/simulated/a"].heard.includes("gateway 1"));

  // As a gateway that plays: asked, agreed, the board is told `gateway 2`, the panel says so, and this computer's root
  // reports the board's mode in its status (plays=1).
  await uses.nth(2).click();
  await asking.waitFor();
  assert.match(await asking.textContent(), /Make this board a gateway that plays\?/);
  assert.match(await asking.textContent(), /plays on as an ordinary device/);
  await asking.getByRole("button", { name: "Make it a gateway that plays" }).click();
  await page.locator('#root-use [aria-checked=true]:has-text("Use as gateway and play")').waitFor({ timeout: 15000 });
  await device.locator("small", { hasText: "Gateway that plays" }).waitFor({ timeout: 15000 });
  assert.ok(boards["/simulated/a"].heard.includes("gateway 2"));
  assert.equal((await host.root.device()).use, "gateway-play");
  const status = async () => (await (await fetch(host.origin + "/api/root", {
    method: "POST",
    headers: { "X-Bricks-Admin": "1", "Content-Type": "application/x-www-form-urlencoded" },
    body: "op=status",
  })).json()).observed;
  for (let i = 0; i < 150 && !(await status())?.plays; ++i) await new Promise((done) => setTimeout(done, 100));
  assert.equal((await status()).plays, true);
  assert.equal((await status()).mac, "080000000001");

  // The board answers as an ordinary device again (`gateway 0` on its console): no use is marked, and the root waits for
  // the organizer, who picks the same use again and agrees: the root tells the board `gateway 2` again.
  const board = boards["/simulated/a"];
  Object.assign(board, { gateway: false, plays: false });
  const told = () => board.heard.filter((line) => line === "gateway 2").length;
  const before = told();
  await page.locator("#root-again").click();
  await device.locator("small", { hasText: "Ordinary device" }).waitFor({ timeout: 15000 });
  assert.equal(await page.locator("#root-use [aria-checked=true]").count(), 0);
  assert.equal(told(), before, "the root does not take the board by itself");
  await uses.nth(2).click();
  await asking.waitFor();
  assert.match(await asking.textContent(), /Make this board a gateway that plays\?/);
  await asking.getByRole("button", { name: "Make it a gateway that plays" }).click();
  await device.locator("small", { hasText: "Gateway that plays" }).waitFor({ timeout: 15000 });
  await page.locator('#root-use [aria-checked=true]:has-text("Use as gateway and play")').waitFor({ timeout: 15000 });
  assert.equal(told(), before + 1);

  // Unplugged, and another plugged in: the panel shows that one.
  boards["/simulated/a"].port?.close();
  delete boards["/simulated/a"];
  boards["/simulated/b"] = new Board("0a0000000002", { root: 1, capability: "full" });
  await page.locator("#root-again").click();
  await device.locator("strong", { hasText: "0a0000000002" }).waitFor({ timeout: 15000 });

  // With a game made ready on it, unplugged: no other root is taken, and the panel shows the one it waits for.
  const second = boards["/simulated/b"];
  second.session = "00000007";
  await page.locator("#root-again").click();
  await until(() => host.root.pick?.ready);
  second.port?.close();
  delete boards["/simulated/b"];
  boards["/simulated/c"] = new Board("0a0000000003", { root: 1 });
  await page.locator("#root-again").click();
  await device.locator("small", { hasText: "unplugged · /simulated/b" }).waitFor({ timeout: 15000 });
  assert.match(await device.locator("strong").textContent(), /0a0000000002/);
  assert.match(await page.locator("#root-why").textContent(), /plug the same one in again/);
  assert.deepEqual(boards["/simulated/c"].heard.filter((line) => line !== "status"), []);

  // In Play, the same board plugged in at another port is the root again, without a click.
  await page.evaluate(() => (location.hash = "#map"));
  boards["/simulated/d"] = second;
  await until(() => host.root.pick?.port === "/simulated/d", 20000);
  assert.equal(host.root.root !== null, true);

  // Unplugged again, and given up once the organizer agrees: the root plugged in beside it is taken then.
  await page.evaluate(() => (location.hash = "#prepare"));
  second.port?.close();
  delete boards["/simulated/d"];
  await page.locator("#root-again").click();
  const forget = page.locator("#root-forget");
  await forget.waitFor({ timeout: 15000 });
  await forget.click();
  await asking.waitFor();
  assert.match(await asking.textContent(), /Stop waiting for 0a0000000002\?/);
  assert.match(await asking.textContent(), /stays on that board\. A new root starts without it\./);
  await asking.getByRole("button", { name: "Cancel" }).click();
  assert.equal(host.root.pick?.ready, true);
  await forget.click();
  await asking.getByRole("button", { name: "Stop waiting" }).click();
  await device.locator("strong", { hasText: "0a0000000003" }).waitFor({ timeout: 15000 });
  await page.locator('#root-use [aria-checked=true]:has-text("Use as root")').waitFor({ timeout: 15000 });
  assert.equal(host.root.pick?.port, "/simulated/c");
  assert.equal(host.root.pick?.ready, false);
  assert.equal(second.session, "00000007");
  assert.deepEqual(errors, []);
  console.log("Admin page: the root at the USB, its switch, the next device, the root waited for, and giving it up passed");
} finally {
  await browser.close();
  await host.close();
  await rm(base, { recursive: true, force: true });
}

{
  const base = await mkdtemp(join(tmpdir(), "tet-admin-runs-"));
  const root = join(base, "game");
  await initProject(root);
  const workspace = new Workspace(root);
  const built = await runProject((await workspace.read()).project);
  assert.ok(built.ok, JSON.stringify(built.diagnostics));
  // A gateway at the USB: this computer is the root.
  const host = await serve(workspace, { serial: serial({ "/simulated/a": new Board("0a0000000001", { gateway: true }) }) });
  const browser = await chromium.launch({ headless: true, executablePath: process.env.CHROMIUM_PATH });
  const errors = [];
  try {
    const page = await browser.newPage();
    page.on("pageerror", (e) => errors.push(e.message));
    await page.goto(host.admin + "?app#prepare");
    await page.locator("body[data-ready]").waitFor();
    await page.locator('#root-use [aria-checked=true]:has-text("Use as gateway")').waitFor({ timeout: 15000 });
    await page.locator("#tool-connect.on").waitFor({ timeout: 15000 });
    const { file: _, ...setup } = built.setups[0];
    const artifact = Buffer.from(built.packageBytes).toString("hex");
    const run = (i) => page.evaluate((game) => tetPage.run(game), {
      artifact, setups: [{ ...setup, name: "Trail " + i }], ...(i === 40 && { names: "no names table" }) });
    const asking = page.locator(".ask[role=alertdialog]");
    for (let i = 1; i <= 40; ++i) {
      const ran = run(i);
      // The first test session that was played asks once; told not to ask again, the others go without a question.
      if (i === 2) {
        await asking.filter({ hasText: "Throw away the test session?" }).waitFor();
        await asking.locator("input[type=checkbox]").check();
        await asking.getByRole("button", { name: "Throw away" }).click();
      }
      assert.equal(await ran, true, "run " + i + ": " + (await page.locator("#notice").textContent()));
      await page.locator("#bar.running", { hasText: "Trail " + i + " · test" }).waitFor();
    }
    // Names that the workspace cannot keep are said, and the game plays without them.
    await page.locator("#notice.error", { hasText: "its names could not be kept" }).waitFor();
    // One setup, and one test session of it, the last.
    const { state } = await (await fetch(host.origin + "/api/workspace")).json();
    assert.deepEqual(state.setups.map((s) => s.name), ["Trail 40"]);
    assert.deepEqual(state.sessions.map((s) => s.name), ["Trail 40 · test"]);
    assert.deepEqual(errors, []);
    console.log("Admin page: Build and run 40 times with a changed setup, one test session left, passed");
  } finally {
    await browser.close();
    await host.close();
    await rm(base, { recursive: true, force: true });
  }
}

{
  const base = await mkdtemp(join(tmpdir(), "tet-admin-revision-"));
  const root = join(base, "game");
  await initProject(root);
  const host = await serve(new Workspace(root), { serial: serial({ "/simulated/a": new Board("0a0000000001", { gateway: true }) }) });
  const browser = await chromium.launch({ headless: true, executablePath: process.env.CHROMIUM_PATH });
  const errors = [];
  try {
    const page = await browser.newPage();
    page.on("pageerror", (e) => errors.push(e.message));
    await page.goto(host.url.replace("/#", "/?open=editor#"));
    await page.locator("#files").getByRole("treeitem", { name: "game.ts", exact: true }).waitFor();
    await command(page, "Build", "Real devices");
    const real = page.frameLocator("#real-devices");
    // Its page waits behind the Editor.
    await real.locator('#root-use [aria-checked=true]:has-text("Use as gateway")').waitFor({ state: "attached", timeout: 15000 });
    await real.locator("#tool-connect.on").waitFor({ state: "attached", timeout: 15000 });
    const catalog = async () => {
      const reply = await fetch(host.origin + "/api/root", {
        method: "POST",
        headers: { "X-Bricks-Admin": "1", "Content-Type": "application/x-www-form-urlencoded" },
        body: "op=catalog",
      });
      return (await reply.json()).games.filter((game) => game.selected).map((game) => [game.name, game.revision]);
    };
    const revision = async () => JSON.parse(await readFile(join(root, "game.build.json"), "utf8")).revision;
    const running = real.locator("#bar.running", { hasText: "Discovery trail · test" });

    // The first build plays as it is.
    await page.locator("#play").click();
    await running.waitFor({ timeout: 120000 });
    assert.deepEqual(await catalog(), [["game", 1]]);
    assert.equal(await revision(), 1);

    // The game's names came with it: a player that the root says it has shows its values by them, not by numbers.
    const { names } = await runProject((await new Workspace(root).read()).project, { names: true });
    const [, type, code, value] = names.split("\n").map((line) => /^value (\d+) (\d+) (\w+)$/.exec(line))
      .find((found) => found && !names.includes(`param ${found[1]} ${found[2]}`));
    await page.route("**/api/root", async (route) => {
      if (new URLSearchParams(route.request().postData()).get("op") !== "live") return route.continue();
      const reply = await route.fetch(), live = await reply.json();
      live.devices.push({ id: "0b0000000001", class: Number(type), kind: "member", heard: 100, admitted: 1, broken: false, values: ["41"] });
      live.classes[type] = { fields: [{ code: Number(code), kind: 0, scope: "" }], components: [] };
      await route.fulfill({ response: reply, json: live });
    });
    await real.locator("#live-devices", { hasText: value + "=41" }).waitFor({ timeout: 30000 });
    assert.doesNotMatch(await real.locator("#live-status").innerText(), /no names/);
    await page.unroute("**/api/root");

    // Changed, of the same revision, it takes the next one, which game.build.json says, and the root plays it.
    await page.locator("#modes [data-mode=editor]").click();
    const game = join(root, "game.ts");
    await writeFile(game, (await readFile(game, "utf8")).replace("atMost(99999)", "atMost(99998)"));
    await page.getByText("Files changed on disk. File → Reload from disk shows them.", { exact: true }).waitFor();
    page.once("dialog", (dialog) => dialog.accept());
    await command(page, "File", "Reload from disk");
    await page.getByText("Saved to disk.", { exact: true }).waitFor();
    await page.locator("#play").click();
    const asking = real.locator(".ask[role=alertdialog]");
    await asking.filter({ hasText: "Throw away the test session?" }).waitFor({ timeout: 120000 });
    await asking.getByRole("button", { name: "Throw away" }).click();
    for (let i = 0; i < 600 && (await catalog())[0]?.[1] !== 2; ++i) await new Promise((done) => setTimeout(done, 100));
    assert.deepEqual(await catalog(), [["game", 2]]);
    await running.waitFor({ timeout: 60000 });
    for (let i = 0; i < 100 && (await revision()) !== 2; ++i) await new Promise((done) => setTimeout(done, 100));
    assert.equal(await revision(), 2);
    assert.match(await page.locator("#status").textContent(), /game\.build\.json now has revision 2/);
    assert.equal(await real.locator("#notice.error").count(), 0, await real.locator("#notice").textContent());
    assert.deepEqual(errors, []);
    console.log("App: ▶ on real devices raises the revision of a changed build, in game.build.json too, and plays it, passed");
  } finally {
    await browser.close();
    await host.close();
    await rm(base, { recursive: true, force: true });
  }
}

{
  const base = await mkdtemp(join(tmpdir(), "tet-admin-lasting-"));
  const root = join(base, "game");
  await initProject(root);
  // The fixture lasting-storm, whose schedule sends other storms: of two minutes, of two minutes, and of five seconds.
  const fixture = new URL("../../ts/games/lasting-storm/", import.meta.url);
  const files = { "game.build.json": JSON.stringify({ name: "lasting-storm", revision: 1 }) };
  for (const name of ["game.ts", "game-generic.ts", "farm-generic.ts"])
    files[name] = (await readFile(new URL(name, fixture), "utf8")).replaceAll("../authoring.js", "./authoring.js");
  const schedule = /schedule: \[[^]*?\n {2}\]/;
  assert.match(files["game.ts"], schedule);
  files["game.ts"] = files["game.ts"].replace(schedule, `schedule: [${[120, 120, 5].map((length, i) =>
    `{ send: storm.send({ zone: 1, length: ${length} }), at: gameTime(${300 + i}), prepared: true }`)}]`);
  const built = await runProject({ version: 1, name: "Lasting storm", active: "game.ts", files });
  assert.ok(built.ok, JSON.stringify(built.diagnostics));
  const host = await serve(new Workspace(root), { serial: serial({ "/simulated/a": new Board("0a0000000001", { gateway: true }) }) });
  const browser = await chromium.launch({ headless: true, executablePath: process.env.CHROMIUM_PATH });
  const errors = [];
  try {
    const page = await browser.newPage();
    page.on("pageerror", (e) => errors.push(e.message));
    await page.goto(host.admin + "?app#prepare");
    await page.locator("body[data-ready]").waitFor();
    await page.locator("#tool-connect.on").waitFor({ timeout: 15000 });
    const artifact = Buffer.from(built.packageBytes).toString("hex");
    const setups = [{ number: 1, name: "Storms", game: "lasting-storm", values: "", devices: "", cards: "" }];
    assert.equal(await page.evaluate((game) => tetPage.run(game), { artifact, setups }), true, await page.locator("#notice").textContent());
    await page.locator("#bar.running").waitFor();
    if (!(await page.locator("#panel").isVisible())) await page.locator("#toggle-panel").click();

    // The root, asked as the page asks it.
    const ask = async (fields) => (await (await fetch(host.origin + "/api/root", {
      method: "POST",
      headers: { "X-Bricks-Admin": "1", "Content-Type": "application/x-www-form-urlencoded" },
      body: new URLSearchParams(fields),
    })).json());
    const entry = async (n) => (await ask({ op: "schedule" })).schedule.entries.find((e) => e.entry === n);
    const asking = page.locator(".ask[role=alertdialog]"), notice = page.locator("#notice");
    const lasting = page.locator("#schedule-list .row.lasting");
    const left = async () => {
      const [, minutes, seconds] = /^ends in (\d+):(\d\d) of play$/.exec(await lasting.locator("small").innerText());
      return Number(minutes) * 60 + Number(seconds);
    };
    /// The next storm of the schedule begins now, by the button; its number in the timeline.
    const begin = async () => {
      await page.locator("#schedule-next").click();
      await asking.getByRole("button", { name: "Now" }).click();
      await lasting.waitFor();
      assert.equal(await lasting.count(), 1);
      const n = Number(await lasting.getAttribute("data-entry"));
      assert.equal(await lasting.locator("strong").innerText(), "Lasting event " + n);
      return n;
    };
    const longer = lasting.getByRole("button", { name: "A minute longer" }), end = lasting.getByRole("button", { name: "End it now" });

    // Underway, it is listed with the time left; a question declined changes nothing.
    assert.equal(await lasting.count(), 0);
    const first = await begin(), { ends } = await entry(first), listed = await left();
    assert.ok(listed > 100 && listed <= 120, `${listed} s left`);
    await longer.click();
    await asking.filter({ hasText: `Make lasting event ${first} last a minute of play longer?` }).getByRole("button", { name: "Cancel" }).click();
    await asking.waitFor({ state: "detached" });
    assert.equal((await entry(first)).ends, ends);

    // A minute longer: its end moves by a minute, on the root and in the list.
    await longer.click();
    await asking.getByRole("button", { name: "Longer" }).click();
    await notice.filter({ hasText: "A minute longer." }).waitFor();
    assert.equal((await entry(first)).ends, ends + 60000);
    const extended = await left();
    assert.ok(extended > 150 && extended <= 180, `${extended} s left`);

    // Ended now: it leaves the list, and the root has its end in the past.
    await end.click();
    await asking.filter({ hasText: `End lasting event ${first} now, on every device?` }).getByRole("button", { name: "End it" }).click();
    await notice.filter({ hasText: "Ended." }).waitFor();
    await lasting.waitFor({ state: "detached" });
    assert.ok((await entry(first)).ends < ends);

    // Ended by somebody else while the question stands: the root refuses, the page says why, and the event leaves the list.
    const second = await begin();
    await end.click();
    const { mac, session, running } = (await ask({ op: "status" })).observed;
    assert.ok((await ask({ op: "end", mac, session, running, entry: second })).acknowledged);
    await asking.getByRole("button", { name: "End it" }).click();
    await page.locator("#notice.error", { hasText: "The root refused: that timeline event has ended." }).waitFor();
    await lasting.waitFor({ state: "detached" });

    // Run out by itself meanwhile: it leaves the list by the page's clock, and is not made longer any more.
    const third = await begin(), { ends: over } = await entry(third);
    assert.equal(await notice.getAttribute("class").then((name) => /error/.test(name)), false);
    await longer.click();
    await lasting.waitFor({ state: "detached" });
    await asking.getByRole("button", { name: "Longer" }).click();
    await page.locator("#notice.error", { hasText: "The root refused: that timeline event has ended." }).waitFor();
    assert.equal((await entry(third)).ends, over);
    assert.equal(await lasting.count(), 0);
    assert.deepEqual(errors, []);
    console.log("Admin page: a lasting event listed, made longer, ended, and one that ended meanwhile refused, passed");
  } finally {
    await browser.close();
    await host.close();
    await rm(base, { recursive: true, force: true });
  }
}
