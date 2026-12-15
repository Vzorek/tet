#!/usr/bin/env node
import { parseArgs } from "node:util";
import { resolve, join } from "node:path";
import { mkdir, readFile, writeFile, lstat, readdir, unlink, stat, access, rm } from "node:fs/promises";
import { spawn } from "node:child_process";
import { Workspace, initProject, defaultBuildFile } from "./workspace.mjs";
import { runProject } from "./operations.mjs";
import { report } from "./report.mjs";
const { version } = JSON.parse(
  await readFile(new URL("../package.json", import.meta.url), "utf8"),
);
const usage = `TET ${version} — local game development
Usage: tet <command> [directory] [options]
  init <directory>       Create an example game in a new or empty directory
  docs [page]            Print a page of the manual, or the list of them
  studio [directory]     Serve Studio and the admin page, open a browser (--no-open, --port); with --session <name>,
                         an agent session: Studio and a simulated game of its own, on a port of its own
  root [directory]       Serve the admin page and the root only (--listen, --address, --port)
  build [directory]      Verify and write .tet/game.tet, .tet/names.txt and .tet/setups/
  bundle [directory]     Build, and write .tet/game.tet-bundle: the game, its names and its setups (--game-only: without setups)
  test [directory]       Build and run scenario.json; write .tet/trace.json (--trace, --no-trace)
                         --explore: play it over many seeds with random inputs, movement, power cuts, joins and leaves,
                         and report hard errors, invariant failures, rules never accepted, journal and timeline use and
                         trades in doubt, each with its seed (--seeds <n>, default 10; --minutes <m>, default 10;
                         --seed <s>: that seed alone, to reproduce a finding)
  mcp [directory]        MCP server over stdio, bound to this directory
  devices                List serial devices as JSON
  deploy [directory|bundle] --port <device>  Build, or take a bundle's game, and install it through RootProxy
  monitor --port <device>            Stream serial output
Options: --json, --listen <port> (studio, root), --address <ip> (root), --port <device> (studio, root: the root's board or
  gateway at this serial port, without looking for one), --session <name> (studio), --no-open, --help, --version
Node.js 24+ is required. No hosted service or agent credentials are needed.\n`;
async function main() {
  const { values, positionals } = parseArgs({
    allowPositionals: true,
    options: {
      help: { type: "boolean" },
      version: { type: "boolean" },
      json: { type: "boolean" },
      "no-open": { type: "boolean" },
      session: { type: "string" },
      listen: { type: "string" },
      address: { type: "string" },
      port: { type: "string" },
      "game-only": { type: "boolean" },
      trace: { type: "boolean" },
      "no-trace": { type: "boolean" },
      explore: { type: "boolean" },
      seeds: { type: "string" },
      seed: { type: "string" },
      minutes: { type: "string" },
    },
  });
  const [command, directory, ...extra] = positionals;
  if (values.version) {
    process.stdout.write(version + "\n");
    return;
  }
  if (values.help || !command) {
    process.stdout.write(usage);
    return;
  }
  if (command === "docs") {
    process.stdout.write(await (await import("./docs.mjs")).docsPage(directory));
    return;
  }
  if (extra.length) throw Error("Too many arguments");
  if (values.trace && values["no-trace"]) throw Error("Give --trace or --no-trace, not both");
  const explore = exploration(command, values);
  const root = resolve(directory ?? "."),
    workspace = new Workspace(root);
  const output = (value) =>
    process.stdout.write(
      JSON.stringify(value, null, values.json ? undefined : 2) + "\n",
    );
  if (command === "init") {
    if (!directory) throw Error("Provide a new directory");
    const made = await initProject(root);
    if (values.json) output(made);
    else
      process.stdout.write(
        `Made a game in ${root}\n` +
          `Agents: read ${join(root, "AGENTS.md")} first.\n` +
          `See it: tet studio${root === process.cwd() ? "" : " " + JSON.stringify(directory)}\n`,
      );
    return;
  }
  if (command === "devices") {
    output(await (await import("./devices.mjs")).devices());
    return;
  }
  if (command === "monitor") {
    if (!values.port) throw Error("--port is required");
    await (await import("./devices.mjs")).monitor(values.port);
    return;
  }
  if (command === "mcp") {
    await workspace.read();
    await (await import("./mcp.mjs")).startMcp(workspace);
    return;
  }
  if (command === "studio" || command === "root") {
    await workspace.read();
    const studio = command === "studio";
    // An agent session (docs/tet.md#agents-in-the-app): simulated devices alone, so neither a root nor its port.
    const session = values.session ?? null;
    if (session !== null) {
      if (!studio) throw Error("--session is for tet studio");
      if (!(await import("./agent.mjs")).sessionName(session))
        throw Error("A session is named with small letters, digits and -, up to 32 of them, not digits alone");
      if (values.port) throw Error("An agent session has no root: --port is for the person's tet studio");
    }
    const server = await import("./server.mjs");
    // Without --listen, tet studio keeps the project's own port, by which the browser keeps the app's choices; an agent session, its own.
    const own = studio && values.listen === undefined;
    const port = Number(values.listen ?? (studio ? await server.projectPort(root, session) : 8787));
    if (!Number.isInteger(port) || port < 0 || port > 65535)
      throw Error("Invalid --listen port");
    if (studio && values.address) throw Error("--address is for tet root");
    const host = await server.serve(workspace, { port, studio, address: values.address, fallback: own, serialPort: values.port ?? null, session });
    if (own) await server.keepPort(root, Number(new URL(host.origin).port), session);
    process.stdout.write(!studio ? host.admin + "\n" : session ? host.url + "\n" : host.url + "\n" + "Admin: " + host.admin + "\n");
    if (studio && !values["no-open"]) {
      const args =
        process.platform === "darwin"
          ? ["open", [host.url]]
          : process.platform === "win32"
            ? ["rundll32", ["url.dll,FileProtocolHandler", host.url]]
            : ["xdg-open", [host.url]];
      const child = spawn(args[0], args[1], { stdio: "ignore" });
      child.on("error", () =>
        process.stderr.write("Open the printed URL in your browser.\n"),
      );
      child.unref();
    }
    // Closing the terminal stops it too, and it takes back what it said in .tet/ (docs/tet.md#agents-in-the-app).
    const stop = () => void host.close();
    for (const signal of ["SIGINT", "SIGTERM", "SIGHUP"]) process.once(signal, stop);
    return;
  }
  if (!["build", "test", "deploy", "bundle"].includes(command))
    throw Error("Unknown command: " + command);
  if (command === "deploy" && !values.port) throw Error("--port is required");
  // A bundle is deployed as it is: its game goes on the root, and its setups are for the admin page (docs/setups.md#bundles).
  // It is refused, as on the admin page, if the root then plays another build of the game (`bundleNotPlayed` there).
  if (command === "deploy" && (await stat(root)).isFile()) {
    const { game } = (await bundles()).readBundle(await readFile(root, "utf8"));
    const installed = await install(values.port, game, "of the bundle ");
    output(installed);
    if (!installed.ok) process.exitCode = 1;
    return;
  }
  // What cannot be built or played is a result too, in JSON (docs/tet.md#tet-test-folder).
  const build = (project) =>
    runProject(project, {
      simulate: command === "test" && !explore,
      explore,
      // The admin page shows the game's values by them (docs/admin.md#names).
      names: command === "build" || command === "bundle",
      // Each seed takes seconds; a slow machine gets a minute a simulated minute.
      ...(explore && { timeout: 120000 + explore.seeds.length * explore.minutes * 60000 }),
      // Unsaid, a long scenario keeps no trace (docs/tet.md#tet-test-folder).
      trace: values.trace ? true : values["no-trace"] ? false : undefined,
    });
  let result, raisedFile = null;
  try {
    const { project } = await workspace.read();
    result = await build(project);
    // A build that the root would not play takes the revision it needs (docs/tet.md#tet-deploy-folder---port-port). It is built so
    // here; game.build.json says it once the root has taken the game, and a deploy that is refused leaves it as it was.
    const needed = command === "deploy" && result.ok && (await neededRevision(values.port, result.packageBytes));
    if (needed) {
      raisedFile = (await bundles()).withRevision(project.files["game.build.json"] ?? defaultBuildFile, needed);
      result = { ...(await build({ ...project, files: { ...project.files, "game.build.json": raisedFile } })), raised: needed };
    }
  } catch (e) {
    output({ ok: false, error: String(e.message ?? e) });
    process.exitCode = 1;
    return;
  }
  if (result.packageBytes) {
    const out = join(root, ".tet");
    try {
      const info = await lstat(out);
      if (!info.isDirectory() || info.isSymbolicLink())
        throw Error(".tet must be a real directory");
    } catch (e) {
      if (e.code !== "ENOENT") throw e;
      await mkdir(out);
    }
    // Refuse existing symlink artifacts before writing.
    const save = async (name, data) => {
      const path = join(out, name);
      try {
        const info = await lstat(path);
        if (!info.isFile() || info.isSymbolicLink())
          throw Error("Invalid output " + name);
      } catch (e) {
        if (e.code !== "ENOENT") throw e;
      }
      await writeFile(path, data);
    };
    await save("game.tet", result.packageBytes);
    const names = result.names === undefined ? "" : await (await bundles()).namesTable(result.packageBytes, result.names);
    if (names) await save("names.txt", names);
    // Names of a build before would be of another game.
    else await rm(join(out, "names.txt"), { force: true });
    // Each setup file as the admin page loads it; those of setups that are gone go too.
    await mkdir(join(out, "setups"), { recursive: true });
    const folder = await lstat(join(out, "setups"));
    if (!folder.isDirectory() || folder.isSymbolicLink())
      throw Error(".tet/setups must be a real directory");
    for (const name of await readdir(join(out, "setups")))
      if (/^\d+\.json$/.test(name)) await unlink(join(out, "setups", name));
    for (const { file, ...setup } of result.setups ?? [])
      await save(
        join("setups", setup.number + ".json"),
        JSON.stringify(setup, null, 2) + "\n",
      );
    // The first setup is made ready where the bundle opens, as Build and run makes it.
    if (command === "bundle") {
      const { readyFirst, writeBundle } = await bundles();
      const setups = values["game-only"] ? [] : readyFirst((result.setups ?? []).map(({ file, ...setup }) => setup));
      await save("game.tet-bundle", writeBundle({ game: result.packageBytes, setups, names }));
    }
    // The engine's trace is JSON text already, hundreds of megabytes in a long scenario: it is written as it is, uncopied.
    if (command === "test" && !explore) {
      const rest = JSON.stringify({ ...result, packageBytes: undefined, trace: undefined }, null, 2);
      await save(
        "trace.json",
        result.trace ? [rest.slice(0, -2) + ',\n  "trace": ', result.trace, "\n}"] : rest,
      );
    }
  }
  if (command === "deploy" && result.ok) {
    const { ok, error, deployment } = await install(values.port, result.packageBytes);
    result = { ...result, ok, ...(error && { error }), ...(deployment && { deployment }) };
    if (ok && raisedFile) await writeFile(join(root, "game.build.json"), raisedFile);
  }
  output(
    explore
      ? { ...result, packageBytes: undefined, setups: undefined }
      : command === "test"
      ? { ...report(result), ...(result.traced === false ? { traced: false } : {}) }
      : { ...result, packageBytes: undefined, names: undefined, metadata: undefined },
  );
  if (!result.ok) process.exitCode = 1;
}
/** What `--explore`, `--seeds`, `--seed` and `--minutes` ask of `tet test`: `{ seeds, minutes }`, or null without `--explore`. */
function exploration(command, values) {
  const whole = (name, least, most) => {
    const n = Number(values[name]);
    if (!Number.isInteger(n) || n < least || n > most) throw Error(`--${name} takes a whole number from ${least} to ${most}`);
    return n;
  };
  if (!values.explore) {
    if (["seeds", "seed", "minutes"].some((name) => values[name] !== undefined)) throw Error("--seeds, --seed and --minutes are for --explore");
    return null;
  }
  if (command !== "test") throw Error("--explore is for tet test");
  if (values.seed !== undefined && values.seeds !== undefined) throw Error("Give --seeds or --seed, not both");
  if (values.trace || values["no-trace"]) throw Error("--explore keeps no trace");
  const minutes = values.minutes === undefined ? 10 : whole("minutes", 1, 1440);
  const seeds = values.seed !== undefined ? [whole("seed", 1, 0xffffffff)]
    : Array.from({ length: values.seeds === undefined ? 10 : whole("seeds", 1, 10000) }, (_, i) => i + 1);
  return { seeds, minutes };
}
/** The revision that a package needs for the root at `port` to play it, or null if it plays as it is (docs/app.md#build-and-run). */
async function neededRevision(port, packageBytes) {
  const controller = await (await import("./devices.mjs")).openDevice(port);
  try {
    const build = await controller.inspect(packageBytes);
    await controller.request("status");
    return (await bundles()).revisionFor((await controller.request("catalog")).games, build);
  } finally {
    await controller.close();
  }
}
/**
 * Installs a game's package on the root at `port`: `{ ok, deployment }`, or `{ ok: false, error }` if the root refuses it, or then plays
 * another build of the game, as the admin page refuses a bundle (`bundleNotPlayed`). `of` names where the revision comes from.
 */
async function install(port, packageBytes, of = "") {
  const controller = await (await import("./devices.mjs")).openDevice(port);
  try {
    const build = await controller.inspect(packageBytes);
    await controller.request("status");
    const deployment = await controller.request("install-package", packageBytes);
    const playing = (await controller.request("catalog")).games.find((game) => game.selected && game.name === build.name);
    if (playing?.id !== build.id)
      return { ok: false, error: `The root plays another build of ${build.name}: revision ${build.revision} ${of}is not the newest there.`, deployment };
    return { ok: true, deployment };
  } catch (e) {
    return { ok: false, error: String(e.message ?? e) };
  } finally {
    await controller.close();
  }
}
/** The bundles of the admin page's setups.js (docs/setups.md#bundles): beside this file in the repository, in dist/ once packed. */
async function bundles() {
  for (const at of ["../../admin/web/setups.js", "../dist/admin/setups.js"]) {
    const url = new URL(at, import.meta.url);
    if (await access(url).then(() => true, () => false)) return import(url.href);
  }
  throw Error("Tet is incomplete: admin/setups.js is missing");
}
// Whoever reads the output may stop early, as `head` does.
process.stdout.on("error", (e) => {
  if (e.code !== "EPIPE") throw e;
  process.exit();
});
main().catch((e) => {
  process.stderr.write(String(e.message ?? e) + "\n");
  process.exitCode = 1;
});
