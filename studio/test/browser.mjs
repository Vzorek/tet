import { openStarter } from "./starter.mjs";
import { command } from "./menu.mjs";
import assert from "node:assert/strict";
import { readFile } from "node:fs/promises";
const { chromium } = await import(
  process.env.PLAYWRIGHT_MODULE || "playwright"
);
const browser = await chromium.launch({
  headless: true,
  executablePath: process.env.CHROMIUM_PATH,
});
const context = await browser.newContext({
  viewport: { width: 1440, height: 1000 },
});
await context.grantPermissions(["clipboard-read", "clipboard-write"]);
const page = await context.newPage();
const errors = [];
page.on("pageerror", (e) => {
  errors.push(e.message);
  console.error("Page:", e.message);
});
page.on("console", (m) => {
  if (m.type() === "error") console.error(m.text());
});
const url = process.env.STUDIO_URL || "http://127.0.0.1:5187";
async function download(id) {
  const event = page.waitForEvent("download");
  const menu = { "export-package": "Export package", "export-project": "Export project file" };
  if (menu[id]) await command(page, "File", menu[id]);
  else await page.locator("#" + id).click();
  return readFile(await (await event).path());
}
async function build() {
  await page.locator("#build").click();
  await page.waitForFunction(
    () =>
      document.querySelector("#diagnostics").textContent.includes("Ready to simulate or export.") ||
      (!document.querySelector("#build").disabled &&
        !document
          .querySelector("#diagnostics")
          .textContent.startsWith("Press ▶")),
    {},
    { timeout: 120000 },
  );
  assert.match(await page.locator("#diagnostics").innerText(), /^package \d+ of 65536 bytes/m);
}
async function seek(time) {
  const slider = page.getByRole("slider", { name: "Simulation time" });
  await slider.fill(String(time));
  await slider.dispatchEvent("input");
  await page.waitForFunction((t) => {
    const root = document.querySelector("#simulator>div").shadowRoot;
    return (
      root.querySelector("output").textContent === (t / 1000).toFixed(3) + " s"
    );
  }, time);
}
async function run() {
  await page.locator("#run").click();
  await page.waitForFunction(() => !document.querySelector("#trace").disabled);
  const widget = page.locator("#simulator");
  await widget.getByRole("button", { name: "Play", exact: true }).click();
  await page.waitForFunction(
    () =>
      Number(
        document
          .querySelector("#simulator>div")
          .shadowRoot.querySelector("input").value,
      ) > 100,
  );
  await widget.getByRole("button", { name: "Pause", exact: true }).click();
  assert.equal(await widget.locator(".error").innerText(), "");
  await seek(6000);
  await page.locator("#input-device").selectOption("1");
}
try {
  await page.goto(new URL("?open=editor", url).href);
  await page.locator("#files [role=treeitem]").first().waitFor();
  assert.equal(await page.evaluate(() => crossOriginIsolated), true);
  await openStarter(page);
  await page.locator("#trace-panel > summary").click();
  console.log("Page loaded");
  await build();
  console.log("Compiled");
  const first = await download("export-package");
  await (
    await import("node:fs/promises")
  ).writeFile("/tmp/studio-starter.tet", first);
  // A package is 'G', the u16 little-endian format version, then its u16 length-prefixed name (docs/storage.md#game).
  const format = Number((await (await import("node:fs/promises")).readFile(new URL("../../include/bricks/tet/format.hpp", import.meta.url), "utf8")).match(/format_version = (\d+);/)[1]);
  assert.equal(first[0], 71);
  assert.equal(first.readUInt16LE(1), format);
  assert.equal(first.readUInt16LE(3), "discovery-trail".length);
  assert.equal(first.subarray(5, 5 + "discovery-trail".length).toString(), "discovery-trail");
  const rootCalls = [];
  const observed = {
    mac: "020000000001",
    session: "00000000",
    setup: "0000",
    game: "0000000000000000",
    seq: "0",
    running: "0",
    error: "none",
    loaded: false,
    started: false,
  };
  await page.route("**/api/root", async (route) => {
    const request = route.request();
    const fields = Object.fromEntries(new URLSearchParams(request.postData()));
    rootCalls.push(fields);
    assert.equal(request.headers()["x-bricks-admin"], "1");
    const result =
      fields.op === "status"
        ? { observed }
        : fields.op === "catalog"
          ? { observed, games: [] }
          : fields.op === "session"
            ? { observed, runtime: {} }
            : { acknowledged: true, object: "0123456789abcdef", observed };
    await route.fulfill({
      status: 200,
      contentType: "application/json",
      body: JSON.stringify(result),
    });
  });
  await page.locator("#deployment-panel > summary").click();
  await page.locator("#connect-root").click();
  await page.waitForFunction(
    () => !document.querySelector("#install-root").disabled,
  );
  await page.locator("#install-root").click();
  await page
    .getByText("Installed package 0123456789abcdef.", { exact: false })
    .waitFor();
  const installation = rootCalls.find((call) => call.op === "install-package");
  assert.ok(installation);
  assert.equal(installation.artifact, first.toString("hex"));
  for (const key of ["mac", "session", "running"])
    assert.equal(installation[key], observed[key]);
  assert.equal(installation.seq, undefined);
  await page.locator("#disconnect-root").click();

  const project = JSON.parse((await download("export-project")).toString());
  await run();
  console.log("Simulated");
  assert.match(
    await page.locator("#device-output").innerText(),
    /Discoveries: 1/,
  );
  const before = JSON.parse((await download("trace")).toString());
  assert.ok(Array.isArray(before.frame.state.devices[1].state.words));
  await seek(0);
  await seek(6000);
  const replay = JSON.parse((await download("trace")).toString());
  assert.deepEqual(replay.frame.state.devices, before.frame.state.devices);
  await page.locator("#send-input").click();
  await seek(6200);
  assert.match(
    await page.locator("#device-output").innerText(),
    /Discoveries: 2/,
  );
  await seek(0);
  await seek(6200);
  assert.match(
    await page.locator("#device-output").innerText(),
    /Discoveries: 2/,
  );
  const widget = page.locator("#simulator");
  await widget
    .getByRole("button", { name: "Edit positions", exact: true })
    .click();
  const box = await widget
    .locator('.node[data-id="1"] circle')
    .first()
    .boundingBox();
  assert.ok(box);
  await page.mouse.move(box.x + box.width / 2, box.y + box.height / 2);
  await page.mouse.down();
  await page.mouse.move(
    box.x + box.width / 2 + 60,
    box.y + box.height / 2 + 15,
    { steps: 10 },
  );
  await page.mouse.up();
  await page
    .getByText(
      "Movement recorded in this run; Export trace saves it for replay.",
      { exact: true },
    )
    .waitFor();
  const moved = JSON.parse((await download("trace")).toString());
  assert.notEqual(moved.frame.state.devices[1].x, 15);
  await seek(0);
  await seek(6200);
  const replayMove = JSON.parse((await download("trace")).toString());
  assert.equal(
    replayMove.frame.state.devices[1].x,
    moved.frame.state.devices[1].x,
  );
  await page
    .locator("#files")
    .getByRole("treeitem", { name: "game.ts", exact: true })
    .click();
  const text = project.files["game.ts"]
    .replace("discoveries.add(1)", "discoveries.add(2)")
    .replace("atMost(99999)", "atMost(99998)");
  await page.locator("#editor").click({ position: { x: 120, y: 80 } });
  await page.keyboard.press("ControlOrMeta+A");
  await page.evaluate((text) => navigator.clipboard.writeText(text), text);
  await page.keyboard.press("ControlOrMeta+V");
  await page.waitForFunction(() => document.querySelector("#run").disabled);
  await page.waitForFunction(
    () =>
      document.querySelector("#storage-status").textContent ===
      "Saved on this browser.",
  );
  const edited = JSON.parse((await download("export-project")).toString());
  assert.match(edited.files["game.ts"], /discoveries.add\(2\)/);
  await page.reload();
  await page.locator("#files [role=treeitem]").first().waitFor();
  await page.locator("#trace-panel > summary").click();
  const restored = JSON.parse((await download("export-project")).toString());
  assert.equal(restored.files["game.ts"], edited.files["game.ts"]);
  await build();
  const second = await download("export-package");
  assert.notDeepEqual(second, first);
  await run();
  console.log("Simulated");
  assert.match(
    await page.locator("#device-output").innerText(),
    /Discoveries: 2/,
  );
  await page.screenshot({
    path: process.env.STUDIO_SCREENSHOT || "/tmp/bricks-studio.png",
  });
  const scenario = JSON.parse(project.files["scenario.json"]);
  scenario.devices[1].name = "Renamed player";
  delete scenario.range;
  await page
    .locator("#files")
    .getByRole("treeitem", { name: "scenario.json", exact: true })
    .click();
  await page.locator("#editor").click({ position: { x: 120, y: 80 } });
  await page.keyboard.press("ControlOrMeta+A");
  await page.evaluate(
    (text) => navigator.clipboard.writeText(text),
    JSON.stringify(scenario, null, 2),
  );
  await page.keyboard.press("ControlOrMeta+V");
  await page.locator("#run").click();
  await page.waitForFunction(() => !document.querySelector("#trace").disabled);
  assert.equal(
    await page.locator('#input-device option[value="1"]').innerText(),
    "Renamed player",
  );
  const renamed = JSON.parse((await download("trace")).toString());
  assert.equal(renamed.frame.state.range, 15);
  await page
    .locator("#files")
    .getByRole("treeitem", { name: "game.ts", exact: true })
    .click();
  // Snapshot validation failures must invalidate the previous build too.
  assert.equal(await page.locator("#export-package").isDisabled(), false);
  await page.locator("#editor").click({ position: { x: 120, y: 80 } });
  await page.keyboard.press("ControlOrMeta+A");
  await page.evaluate(() =>
    navigator.clipboard.writeText("//" + "x".repeat(2 * 1024 * 1024)),
  );
  await page.keyboard.press("ControlOrMeta+V");
  await page.waitForFunction(() =>
    document
      .querySelector("#status")
      .textContent.includes("Project exceeds 2 MiB"),
  );
  assert.equal(await page.locator("#export-package").isDisabled(), true);
  assert.equal(await page.locator("#run").isDisabled(), true);
  assert.equal(
    await page.evaluate(() => {
      const event = new Event("beforeunload", { cancelable: true });
      window.dispatchEvent(event);
      return event.defaultPrevented;
    }),
    true,
  );
  // Invalid source must not leave the previous package exportable.
  await page.locator("#editor").click({ position: { x: 120, y: 80 } });
  await page.keyboard.press("ControlOrMeta+A");
  await page.evaluate(() =>
    navigator.clipboard.writeText("export default ???"),
  );
  await page.keyboard.press("ControlOrMeta+V");
  await page.locator("#build").click();
  await page.waitForFunction(
    () => !document.querySelector("#build").disabled,
    {},
    { timeout: 120000 },
  );
  assert.equal(await page.locator("#export-package").isDisabled(), true);
  assert.equal(await page.locator("#run").isDisabled(), true);
  await page
    .locator("#files")
    .getByRole("treeitem", { name: "scenario.json", exact: true })
    .click();
  await page.locator("#build-problems button").first().click();
  assert.equal(await page.locator("#file-name").innerText(), "game.ts");
  assert.deepEqual(errors, []);
  console.log(
    "Studio: real browser compile, actual TET runtime, replay, input retention, source-change behavior, persistence, package export and invalid-build rejection passed",
  );
} catch (e) {
  console.error(
    "Diagnostics:",
    await page
      .locator("#diagnostics")
      .innerText()
      .catch(() => ""),
  );
  console.error(
    "Status:",
    await page
      .locator("#status")
      .innerText()
      .catch(() => ""),
  );
  await page.screenshot({ path: "/tmp/studio-failure.png" }).catch(() => {});
  throw e;
} finally {
  await browser.close();
}
