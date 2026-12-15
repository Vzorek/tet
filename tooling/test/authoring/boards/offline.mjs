// The admin page without a service, with the root at the browser's own USB (devices/README.md#from-the-browser): Web Serial as Chromium has it, whose bytes go to
// the board through console.py, as flasher/test/board.mjs does through bridge.py. The page is $TET_BOARDS_PAGE, as admin/CMakeLists.txt's `admin-static` makes it.
import { createServer } from "node:http";
import { readFile } from "node:fs/promises";
import { extname, join, normalize } from "node:path";
import { assert, claimed, consoles, healthy, Organizer, part, project, until } from "./parts.mjs";

const mime = { ".html": "text/html", ".js": "text/javascript", ".css": "text/css", ".wasm": "application/wasm", ".png": "image/png", ".webmanifest": "application/manifest+json" };

/** Serves a folder, as any web host would. */
async function serve(folder) {
  const server = createServer(async (request, response) => {
    const path = normalize(new URL(request.url, "http://host").pathname).replace(/\/$/, "/index.html");
    try {
      const bytes = await readFile(join(folder, path));
      response.writeHead(200, { "Content-Type": mime[extname(path)] ?? "application/octet-stream" }).end(bytes);
    } catch { response.writeHead(404).end(); }
  });
  await new Promise((done) => server.listen(0, "127.0.0.1", done));
  return { url: `http://127.0.0.1:${server.address().port}/`, close: () => server.close() };
}

/** `navigator.serial` with one board, allowed once a person chose it; its bytes go through `toBoard` and come by `fromBoard`. */
const usb = () => {
  const text = (data) => btoa(Array.from(new Uint8Array(data.buffer, data.byteOffset, data.byteLength), (c) => String.fromCharCode(c)).join(""));
  let out = null;
  const port = Object.assign(new EventTarget(), {
    connected: true, readable: null, writable: null, getInfo: () => ({ usbVendorId: 0x303a, usbProductId: 0x1001 }),
    async open({ baudRate }) {
      this.readable = new ReadableStream({ start(controller) { out = controller; } });
      this.writable = new WritableStream({ write: (data) => toBoard({ write: text(data) }) });
      await toBoard({ raw: true });
    },
    async close() {
      if (this.readable?.locked || this.writable?.locked) throw new Error("locked");
      out = null;
      this.readable = this.writable = null;
      await toBoard({ raw: false });
    },
    // The board's lines stay as they are: another reader has the console too.
    setSignals: async () => {},
  });
  window.fromBoard = ({ data, lost }) => {
    if (data) out?.enqueue(Uint8Array.from(atob(data), (c) => c.charCodeAt(0)));
    else if (lost) { out?.error(new DOMException("The device has been lost.", "NetworkError")); out = null; }
  };
  Object.defineProperty(navigator, "serial", { value: Object.assign(new EventTarget(), {
    getPorts: async () => (localStorage.allowed ? [port] : []),
    requestPort: async () => { localStorage.allowed = "1"; return port; },
  }) });
};

await part("boards-offline", "The page without a service, with the root at the browser's USB", async (j, bench) => {
  const folder = process.env.TET_BOARDS_PAGE;
  assert.ok(folder, "TET_BOARDS_PAGE: the folder of the page without a service");
  const boards = await claimed(j, bench, ["s3-root", "semaphore"]), [root, player] = boards;
  const host = await serve(folder);
  let page, organizer;

  try {
    await j.step("A game as one file", {
      goal: "Take my game to a computer that has only a browser.",
      expect: "One file holds the game and its setup.",
    }, async ({ text }) => {
      await project(j, `import { createSetup } from "./authoring.js";
import * as rules from "./game.js";

const setup = createSetup(rules, { number: 1, name: "Woodcutters" });
setup.materialize(rules.cutter).linkByMac("${player.mac}", { team: 1 });
export default setup;
`);
      const made = j.tet("bundle", "my-game");
      assert.equal(made.status, 0, made.stderr);
      text("tet bundle", made.stdout);
    });

    await j.step("The root at the browser's USB", {
      goal: "Open the page and connect the root, without installing anything.",
      expect: "The plug asks for the device once; the page then shows what it is.",
    }, async ({ shot, text }) => {
      page = await j.page();
      page.setDefaultTimeout(60_000);
      organizer = new Organizer(page);
      await page.exposeFunction("toBoard", (what) => root.send(what));
      root.onData = (it) => page.evaluate((it) => window.fromBoard(it), it).catch(() => {});
      await page.addInitScript(usb);
      await page.goto(host.url);
      await page.locator("body[data-ready]").waitFor();
      await shot(page, "The page, before the root");
      await page.locator("#tool-connect").click();
      await page.locator("#root-device strong", { hasText: root.mac }).waitFor();
      await shot(page, "The board, not the root yet");
      await page.locator("#root-use").getByRole("radio", { name: "Use as root" }).first().click();
      text("What it asks", await organizer.agree("root", "Make it the root"));
      await page.locator("#tool-connect.on").waitFor();
      await until(async () => (await root.status()).root === "1", "the board to be the root");
      await shot(page, "It is the root");
    });

    await j.step("The bundle opens, and the game plays", {
      goal: "Open my file, make the game ready and start it.",
      expect: "The game and its setup are there after one question; the device joins; its cut shows.",
    }, async ({ shot, text }) => {
      await page.locator("#package-file").setInputFiles(join(j.folder, ".tet/game.tet-bundle"));
      const asked = page.locator(".ask[role=alertdialog]");
      await asked.waitFor();
      text("What it asks", await asked.innerText());
      await asked.getByRole("button").first().click();
      // It is made ready at once, as the bundle says.
      await until(async () => (await player.status()).setup === "0001", `${player.name} to join`, 120_000);
      await shot(page, "Made ready");
      await organizer.toPlay();
      await organizer.tool("play").click();
      await organizer.agree("tart", "Start");
      await organizer.running();
      await until(() => player.press("tap"), `${player.name} to cut`, 30_000);
      assert.equal(await until(() => root.ask("share", /^TET SHARED 0 1$/), "the root to count it"), "TET SHARED 0 1");
      await organizer.panel();
      await until(async () => (await organizer.shown("value 0")) === 1, "the page to show a pile of 1");
      await shot(page, "The cut shows");
      text("Each console", consoles(boards));
    });

    await j.step("The root restarts, and the page is opened anew", {
      goal: "Lose nothing when the root restarts or the browser is closed.",
      expect: "The page finds the root again by itself, with the game paused as it was.",
    }, async ({ shot }) => {
      await root.reset();
      await organizer.paused();
      await page.reload();
      await page.locator("body[data-ready]").waitFor();
      await page.locator("#bar.paused").waitFor();
      await shot(page, "After a reload");
      await organizer.tool("play").click();
      await organizer.agree("esume", "Resume");
      await organizer.running();
      await until(() => player.press("tap"), `${player.name} to cut again`, 30_000);
      await organizer.panel();
      await until(async () => (await organizer.shown("value 0")) === 2, "the page to show a pile of 2");
      await organizer.tool("play").click();
      await organizer.agree("ause", "Pause");
      await organizer.paused();
      await shot(page, "The end");
    });

    await healthy(j, bench);
  } finally {
    root.onData = null;
    host.close();
  }
});
