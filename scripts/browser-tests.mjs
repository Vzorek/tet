#!/usr/bin/env node
/**
 * Runs the tests that need a browser and no board (docs/development.md#browser-tests), for a person, scripts/test-all.sh and the
 * release's workflow alike:
 *
 *     node scripts/browser-tests.mjs [options] [<suite or group>...]     all of them by default
 *
 *     --list             names the suites and stops
 *     --check            only tells, by its exit code, whether a browser can be driven
 *     --builds <folder>  where it builds what the tests need (build/browser)
 *     --built            takes what is in that folder as it is, and builds nothing
 *     --stage <folder>   the firmwares for the flasher's page, as `scripts/firmware.py build` made them; by default it builds them,
 *                        which needs ESP-IDF
 *     --failures <folder>  where the output and screenshots of the suites that failed go (<builds>/failures)
 *
 * `node scripts/package.mjs` comes first: it builds Studio and the tooling. Playwright is the module PLAYWRIGHT_MODULE names, else the
 * one of scripts/browser/package.json, once `npm ci --prefix scripts/browser` and its `playwright install chromium firefox` put it there;
 * CHROMIUM_PATH and FIREFOX_PATH name others. All suites are of Chromium but tooling/firefox. Without a browser that a suite asked for
 * needs, it fails before any runs. All suites run, one after another, also after
 * one that failed; then it prints each with its result and time, and fails if one did.
 */
import { spawn } from "node:child_process";
import { createWriteStream, existsSync } from "node:fs";
import { mkdir, mkdtemp, rm } from "node:fs/promises";
import { createServer } from "node:net";
import { tmpdir } from "node:os";
import { join, resolve } from "node:path";
import { fileURLToPath, pathToFileURL } from "node:url";
import { parseArgs } from "node:util";

const tet = fileURLToPath(new URL("..", import.meta.url)), own = join(tet, "scripts/browser");
const { values: options, positionals: asked } = parseArgs({
  allowPositionals: true,
  options: {
    list: { type: "boolean" }, check: { type: "boolean" }, builds: { type: "string", default: join(tet, "build/browser") },
    built: { type: "boolean" }, stage: { type: "string" }, failures: { type: "string" },
  },
});
const builds = resolve(options.builds), failures = resolve(options.failures ?? join(builds, "failures"));
const at = (...path) => join(builds, ...path);
/// One suite takes at most some minutes; one that hangs is stopped.
const longest = 20 * 60 * 1000;
const running = new Set();

/// Stops a program and what it started, and waits until its output has ended.
async function stop(child) {
  const closed = running.has(child) && new Promise(done => child.on("close", done));
  try { process.kill(-child.pid, "SIGKILL"); } catch { /* Gone already. */ }
  await closed;
}
for (const signal of ["SIGINT", "SIGTERM"])
  process.on(signal, () => { running.forEach(stop); process.exit(1); });

/// Starts a program in a group of its own, with its output here and in `log`.
function start([command, ...args], { env = {}, log } = {}) {
  const child = spawn(command, args, { cwd: tet, env: { ...process.env, ...env }, stdio: ["ignore", "pipe", "pipe"], detached: true });
  running.add(child);
  child.on("close", () => running.delete(child));

  for (const [from, to] of [[child.stdout, process.stdout], [child.stderr, process.stderr]]) {
    from.pipe(to, { end: false });
    if (log) from.pipe(log, { end: false });
  }
  return child;
}

/// Runs a program to its end, and throws unless it succeeds.
async function run(line, how) {
  const child = start(line, how);
  let late = false;
  const timer = setTimeout(() => { late = true; stop(child); }, longest);
  const status = await new Promise((done, fail) => child.on("error", fail).on("close", done));
  clearTimeout(timer);
  if (late) throw Error(`${line[0]} ${line[1]} was stopped after ${longest / 60000} minutes`);
  if (status !== 0) throw Error(`${line.slice(0, 3).join(" ")} failed`);
}

async function freePort() {
  const server = createServer();
  await new Promise(done => server.listen(0, "127.0.0.1", done));
  const { port } = server.address();
  await new Promise(done => server.close(done));
  return port;
}

/// Runs `act` with the address of the server that `line` starts at a port, and stops it.
async function withServer(line, how, act) {
  const port = await freePort(), url = `http://127.0.0.1:${port}`, server = start(line(String(port)), how);
  let ended = false;
  server.on("error", () => { ended = true; }).on("close", () => { ended = true; });

  try {
    for (const end = Date.now() + 20000; !(await fetch(url).catch(() => null)); await new Promise(done => setTimeout(done, 100)))
      if (ended || Date.now() > end) throw Error(`${line(port)[0]} did not start`);
    await act(url);
  } finally {
    await stop(server);
  }
}

const withStudio = (how, act) => withServer(
  port => ["node", "studio/node_modules/vite/bin/vite.js", "preview", "studio", "--host", "127.0.0.1", "--port", port, "--strictPort"], how, act);

/// The admin's service on a new workspace, its root at the terminal `terminal` if given.
async function withAdmin(how, terminal, act) {
  const workspace = await mkdtemp(join(tmpdir(), "tet-browser-admin-"));
  try {
    await withServer(port => [at("admin-native/admin-service"), workspace, at("admin-wasm/web"), port, ...terminal ? [terminal] : []], how, act);
  } finally {
    await rm(workspace, { recursive: true, force: true });
  }
}

/// Tet's own root with simulated devices around it (test/live_console_demo.cpp), at a pseudo-terminal that the admin's service opens.
async function withDemo(game, how, act) {
  const folder = await mkdtemp(join(tmpdir(), "tet-browser-demo-")), terminal = join(folder, "root");
  const demo = start([at("cpp/live_console_demo"), at("cpp/bayou_js"), terminal, ...game === "full-charging" ? [] : [game]], how);

  try {
    for (const end = Date.now() + 20000; !existsSync(terminal); await new Promise(done => setTimeout(done, 100)))
      if (demo.exitCode !== null || Date.now() > end) throw Error("live_console_demo did not start");
    await withAdmin(how, terminal, url => act({ ADMIN_URL: url, NAMES_FILE: at("cpp/bayou_js", game, "names.txt") }));
  } finally {
    await stop(demo);
    await rm(folder, { recursive: true, force: true });
  }
}

/// `how` with more in its environment.
const also = (how, env) => ({ ...how, env: { ...how.env, ...env } });
const onStudio = name => how => withStudio(how, url => run(["npm", "--prefix", "studio", "run", "test:" + name], also(how, { STUDIO_URL: url + "/" })));
const onDemo = (game, test) => how => withDemo(game, how, env => run(["node", "admin/test/" + test], also(how, env)));

/// The suites, by group.
const suites = {
  studio: {
    // Starts its own server: the example and bundles on simulated devices, and the isolation of a project's code.
    simulator: how => run(["npm", "--prefix", "studio", "run", "test:simulator"], how),
    ...Object.fromEntries(["browser", "explorer", "examples", "menu", "projects", "scenario", "deployment-browser", "runtime-problems",
      "definition-diagnostics", "editor-imports"].map(name => [name, onStudio(name)])),
  },
  tooling: {
    browser: how => run(["node", "tooling/test/browser.mjs"], how),
    "admin-browser": how => run(["node", "tooling/test/admin-browser.mjs"], how),
    // The pages that the app shows in frames, in both browsers: the one suite in Firefox.
    frames: how => run(["node", "tooling/test/frames-browser.mjs"], how),
    firefox: how => run(["node", "tooling/test/frames-browser.mjs"], also(how, { BROWSER: "firefox" })),
  },
  admin: {
    offline: how => run(["python3", "admin/test/offline.py", at("admin-wasm/static")], how),
    root: how => run(["python3", "admin/test/root_service.py", at("admin-native/admin-service"), at("admin-wasm/web"), "--browser"], how),
    browser: how => withAdmin(how, null, url => run(["node", "admin/test/browser.mjs"], also(how, { ADMIN_URL: url }))),
  },
  live: {
    view: onDemo("full-charging", "live-browser.mjs"),
    conflicts: onDemo("raid-boss", "conflicts-browser.mjs"),
  },
  flasher: {
    page: how => run(["node", "flasher/test/page.mjs", at("flasher-site")], how),
  },
};

/// Builds what a group's suites need and `node scripts/package.mjs` does not.
async function buildAdmin() {
  await run(["cmake", "-S", "admin", "-B", at("admin-native")]);
  await run(["cmake", "--build", at("admin-native"), "-j4", "--target", "admin-service"]);
  await run(["emcmake", "cmake", "-S", "admin", "-B", at("admin-wasm")]);
  await run(["cmake", "--build", at("admin-wasm"), "-j4"]);
}
async function buildDemo() {
  await run(["cmake", "-S", "test", "-B", at("cpp")]);
  await run(["cmake", "--build", at("cpp"), "-j4", "--target", "live_console_demo"]);
}
async function buildSite() {
  const firmware = ["python3", "scripts/firmware.py", "--builds", at("flasher-builds"), "-j4"], stage = resolve(options.stage ?? at("flasher-stage"));
  if (!options.stage) await run([...firmware, "build", stage, "--dirty"]);
  await run([...firmware, "site", at("flasher-site"), stage, "--bench", "--studio", "studio/dist"]);
}

const all = Object.entries(suites).flatMap(([group, its]) => Object.entries(its).map(([name, act]) => ({ group, name: `${group}/${name}`, act })));

if (options.list) {
  for (const { name } of all) console.log(name);
  process.exit();
}

for (const what of asked)
  if (!all.some(suite => [suite.name, suite.group].includes(what))) {
    console.error(`There is no suite or group ${what}; --list names them`);
    process.exit(2);
  }

const wanted = all.filter(suite => !asked.length || asked.includes(suite.name) || asked.includes(suite.group));

// Whether the browsers can be driven, before anything is built.
const installed = join(own, "node_modules/playwright/index.mjs");
const named = process.env.PLAYWRIGHT_MODULE ?? (existsSync(installed) ? installed : "playwright");
const playwright = named.startsWith("/") ? pathToFileURL(named).href : named;
try {
  const kinds = await import(playwright), inFirefox = ({ name }) => name === "tooling/firefox";
  for (const [kind, title, needed] of [["chromium", "Chromium", !wanted.every(inFirefox)], ["firefox", "Firefox", wanted.some(inFirefox)]]) {
    if (!needed) continue;
    const browser = await kinds[kind].launch({ headless: true, executablePath: process.env[kind.toUpperCase() + "_PATH"] });
    console.log(`${title} ${browser.version()}`);
    await browser.close();
  }
} catch (error) {
  console.error(`No browser: ${error.message}\nInstall it with\n  npm ci --prefix scripts/browser\n  npx --prefix scripts/browser playwright install chromium firefox\n` +
    "or name an installed one in PLAYWRIGHT_MODULE, CHROMIUM_PATH and FIREFOX_PATH.");
  process.exit(1);
}
if (options.check) process.exit();

const groups = new Set(wanted.map(suite => suite.group));

for (const [group, file] of [["studio", "studio/dist/index.html"], ["tooling", "tooling/dist/web/index.html"], ["flasher", "studio/dist/index.html"]])
  if (groups.has(group) && !existsSync(join(tet, file))) {
    console.error(`${file} is not there: node scripts/package.mjs builds it`);
    process.exit(1);
  }

/// Where the output and screenshots of a suite go; only those of the suites that failed stay.
const folderOf = ({ name }) => join(failures, name.replace("/", "-"));
for (const suite of wanted) await rm(folderOf(suite), { recursive: true, force: true });

if (!options.built) {
  if (groups.has("studio") && !existsSync(join(tet, "ts/dist/analysis/game-build-cli.js"))) await run(["npm", "run", "compile", "--prefix", "ts"]);
  if (groups.has("admin") || groups.has("live")) await buildAdmin();
  if (groups.has("live")) await buildDemo();
  if (groups.has("flasher")) await buildSite();
}

const results = [];
for (const suite of wanted) {
  const { name, act } = suite, folder = folderOf(suite);
  console.log(`\n== ${name}`);
  await mkdir(folder, { recursive: true });
  const log = createWriteStream(join(folder, "output.log")), began = Date.now();
  let result = "passed";

  try {
    await act({ log, env: { PLAYWRIGHT_MODULE: pathToFileURL(join(own, "playwright.mjs")).href, TET_PLAYWRIGHT: playwright, TET_BROWSER_SHOTS: folder } });
  } catch (error) {
    result = "failed";
    console.error(`${name}: ${error.message}`);
    log.write(error.message + "\n");
  }

  await new Promise(done => log.end(done));
  if (result === "passed") await rm(folder, { recursive: true });
  results.push({ name, result, seconds: Math.round((Date.now() - began) / 1000) });
}

console.log(`\n${"suite".padEnd(32)} ${"result".padEnd(8)} seconds`);
for (const { name, result, seconds } of results) console.log(`${name.padEnd(32)} ${result.padEnd(8)} ${String(seconds).padStart(7)}`);

if (results.some(({ result }) => result === "failed")) {
  console.error(`Output and screenshots of what failed: ${failures}`);
  process.exit(1);
}
