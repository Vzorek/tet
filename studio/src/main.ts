import { diskProjectLibrary } from "./disk-project";
import { createProjectLibrary, type StoredProject } from "./project-library";
import { mountProjectLibrary } from "./projects-ui";
import { mountScenarioEditor } from "./scenario-editor";
import {
  normalizeDiagnostic,
  type BuildDiagnostic,
  renderBuildDiagnostics,
  renderWarnings,
  runtimeProblems,
} from "./diagnostics";
import { mountDeployment } from "./deployment";
import "./deployment.css";
import { mountApp, type SimulatedGame } from "./app";
import { connectAgent } from "./agent";
import { menuWord, say, translatePage } from "./words";
import { createWorkbench } from "./workbench";
import { Simulator } from "../../.bricks/schwi/web/src/core";
import { mountVisualizer } from "../../.bricks/schwi/web/src/visualizer";
import { WorkerClient } from "./rpc";
import { examples } from "./examples";
import { mountMenuBar, type MenuEntry } from "./menu";
import { validateProject, type Project } from "./project";
import { keysOfRows, scenarioMistakes } from "./scenario";
import { scenarioValues } from "../../ts/analysis/scenario-values";
import type { RuntimePackage } from "../../ts/analysis/runtime-package";
import { formatSizes } from "../../ts/analysis/package-size";
import { IsolatedWorker } from "../simulator/isolated.js";
import { adapterFile, buttonsOf, valuesOf } from "../simulator/game.js";
import { bundleLimit, bundleTooLarge, namesTable, readyFirst, withRevision, writeBundle } from "../../admin/web/setups.js";
import "./style.css";
// On the site, the app keeps itself for use offline, and its service worker isolates it, as the compiler needs; the first visit is
// isolated once that worker is there (docs/flasher.md#the-site).
if ("keep" in document.documentElement.dataset && navigator.serviceWorker) {
  if (!crossOriginIsolated)
    navigator.serviceWorker.addEventListener("controllerchange", () => location.reload(), { once: true });
  void navigator.serviceWorker.register("./sw.js", { updateViaCache: "none" }).catch(() => {});
}
const el = <T extends HTMLElement = HTMLElement>(id: string) =>
  document.getElementById(id) as T;
const button = (id: string) => el<HTMLButtonElement>(id);
/** What the status line said last as an error, for an agent that asked for what failed. */
let lastError = "";
const status = (text: string, error = false) => {
  if (error) lastError = text;
  el("status").textContent = text;
  el("status").classList.toggle("error", error);
};
/**
 * Says in the bar, in every mode, what the last build does or did: building; built; or failed, with the way to its problems in the
 * Editor (docs/app.md#build-and-run). Each says it once: a failure stays until the next build, or until it is closed.
 */
let shownBuild: ReturnType<typeof setTimeout> | undefined;
/** What the status line says of a build that failed, until one that does not takes it back. */
let buildFault = "";
const faulty = (text: string) => status((buildFault = text), true);
const mended = () => {
  if (buildFault && el("status").textContent === buildFault) status("");
  buildFault = "";
};
function buildState(state: "building" | "built" | "failed" | "", text = "") {
  const box = el("build-state"), open = button("build-state-open");
  clearTimeout(shownBuild);
  box.hidden = !state;
  box.dataset.state = state;
  button("build").dataset.state = state;
  box.querySelector("span")!.textContent = text || (state ? say(state === "failed" ? "buildFailed" : state) : "");
  open.hidden = state !== "failed";
  open.textContent = say("problems");
  if (state === "built") shownBuild = setTimeout(() => buildState(""), 4000);
}
const download = (name: string, data: BlobPart, type = "application/json") => {
  const url = URL.createObjectURL(new Blob([data], { type }));
  const a = document.createElement("a");
  a.href = url;
  a.download = name;
  a.click();
  setTimeout(() => URL.revokeObjectURL(url), 1000);
};
let project: Project = examples[0].project(),
  compiler: WorkerClient | undefined,
  simWorker: WorkerClient | undefined,
  packageBytes: Uint8Array | undefined,
  /** The setups of the built game, each as `tet build` writes it to `.tet/setups/` (docs/setups.md). */
  builtSetups: { number: number }[] = [],
  fieldNames = "",
  /** Per class of the built game, the setup keys a row of it may give, also those the setup tool works out (docs/setups.md). */
  rowKeys = new Map<string, string[]>(),
  /** The built game's metadata, for the values the setup tool works out for the scenario's devices (`played`). */
  builtMetadata: RuntimePackage | undefined,
  builtSources = "",
  /** What the newest build that succeeded warns of or remarks: ▶ shows it too, also when it need not build again. */
  builtProblems: BuildDiagnostic[] = [],
  builtName = "studio-game",
  selected = 0,
  busy = false,
  storageBlocked = false;
const disk = diskProjectLibrary();
const library = disk?.library ?? createProjectLibrary();
const savedMessage = disk ? "Saved to disk." : "Saved on this browser.";
let projectId: string | undefined,
  switching = false;
let deployment: ReturnType<typeof mountDeployment> | undefined;
let menu: ReturnType<typeof mountMenuBar> | undefined;
let scenarioEditor: ReturnType<typeof mountScenarioEditor> | undefined;
let writes: Promise<void> = Promise.resolve();
function persist(id: string, value: Project) {
  const copy = structuredClone(value);
  const result = writes.catch(() => {}).then(() => library.save(id, copy));
  writes = result;
  return result;
}
try {
  let record = await library.current();
  if (!record) {
    const first = (await library.list())[0];
    record = first
      ? await library.open(first.id)
      : await library.create(project);
  }
  projectId = record.id;
  project = record.project;
} catch (e) {
  // A folder that cannot be read shows no other game in its place: it would look as if the author's was gone.
  if (disk) await unreadable(e);
  storageBlocked = true;
  status("Saved project could not be loaded: " + String(e), true);
}
/** Says why the folder of `tet studio` cannot be shown, and goes no further: its button loads the page again. */
async function unreadable(e: unknown): Promise<never> {
  const box = el("unreadable");
  box.querySelector("p")!.textContent = e instanceof Error ? e.message : String(e);
  box.querySelector("button")!.onclick = () => location.reload();
  box.hidden = false;
  return new Promise(() => {});
}
let saveTimer: ReturnType<typeof setTimeout> | undefined;
let saveRevision = 0,
  savedRevision = 0;
/** What of a project `tet studio` keeps on the disk: not which file is open. */
const onDisk = ({ files, directories }: Project) => JSON.stringify([Object.entries(files).sort(([a], [b]) => (a < b ? -1 : 1)), [...(directories ?? [])].sort()]);
let savedContent = onDisk(project);
const unsaved = () => saveRevision !== savedRevision;
const workbench = await createWorkbench(
  project,
  (next) => {
    project = next;
    el("file-name").textContent = project.active;
    el("dirty").textContent =
      sources() === builtSources ? "Built source" : "Source changed";
    controls();
    scenarioEditor?.sync();
    if (!switching) save();
  },
  (name) => {
    project.active = name;
    el("file-name").textContent = name;
  },
  (e) => {
    packageBytes = undefined;
    saveRevision++;
    el("dirty").textContent = "Invalid project edits";
    controls();
    status(String(e), true);
  },
);
function sources() {
  return JSON.stringify(
    Object.fromEntries(
      Object.entries(project.files).filter(
        ([p]) => p !== "scenario.json" && p !== "players.ts",
      ),
    ),
  );
}
function controls() {
  deployment?.update();
  for (const id of ["build", "play", "stage-run"]) button(id).disabled = busy || switching;
  button("run").disabled = busy || !packageBytes || sources() !== builtSources;
  menu?.refresh();
}
/** Nothing runs: a project may be opened, built or saved. */
const idle = () => !busy && !switching;
const built = () => !!packageBytes && sources() === builtSources;
function save() {
  // Opening a file changes nothing on the disk, and must not fail because something there did.
  if (disk && !unsaved() && onDisk(project) === savedContent) return;
  const revision = ++saveRevision;
  if (storageBlocked || !projectId) {
    el("storage-status").textContent =
      "Stored project could not be read. Import or restore explicitly to replace it.";
    return;
  }
  el("storage-status").textContent = "Saving…";
  clearTimeout(saveTimer);
  const id = projectId,
    copy = structuredClone(project);
  saveTimer = setTimeout(
    () =>
      void persist(id, copy).then(
        () => {
          savedRevision = revision;
          savedContent = onDisk(copy);
          if (revision !== saveRevision) return;
          saidOfDisk(savedMessage);
        },
        (e) => {
          if (revision !== saveRevision) return;
          saidOfDisk("Save failed: " + e.message, true);
        },
      ),
    250,
  );
}
function saidOfDisk(text: string, error = false) {
  el("storage-status").textContent = text;
  el("storage-status").classList.toggle("error", error);
}
async function install(next: Project) {
  await workbench.replace(next);
  el("project-name").textContent = project.name;
  controls();
}
el("project-name").textContent = project.name;
// The bar's words, in the language of the admin page in its frame, as it changes.
translatePage(() => {
  app.refresh();
  menu?.refresh();
});
/** The app's modes and targets (docs/app.md). */
const app = mountApp({
  editor: el("main"),
  stage: el("stage"),
  empty: el("stage-empty"),
  silent: el("stage-silent"),
  modes: el("modes"),
  target: button("target"),
  targetMenu: el("target-menu"),
  status,
  project: () => projectId ?? project.name,
  trouble: (what) => {
    if ("why" in what) {
      const file = adapterFile(project.files, what.className, what.deviceType);
      void addProblem({ file, message: `${what.name} has stopped: ${what.why}. Its device runs ${file ?? "no adapter that was found"} and the rules of "${what.className}".` });
    } else {
      void addProblem({ ...what.place, message: what.message });
      buildState("failed");
    }
  },
  onChange: () => menu?.refresh(),
  // In an agent session, the same game again is the session's.
  again: () => void sessionRequest("run", { again: true }).then(() => watchSession()).catch((e) => status(String(e.message ?? e), true)),
});
function makeSimulator() {
  let worker: WorkerClient | undefined;
  const instance = new Simulator<any, any, any>({
    async load(input) {
      const [code, script, wasm] = await Promise.all([
        text("simulator/trace.js"),
        text("wasm/tet_simulator.js"),
        bytes("wasm/tet_simulator.wasm"),
      ]);
      const next = new WorkerClient(new IsolatedWorker(code), 30000);
      try {
        const frame = await next.call("load", [
          input.hex,
          input.scenario,
          { script, wasm },
        ]);
        worker?.dispose();
        worker = next;
        if (simulator === instance) simWorker = next;
        return frame;
      } catch (e) {
        next.dispose();
        throw e;
      }
    },
    seek(time) {
      if (!worker) throw new Error("Run a simulation first");
      return worker.call("seek", [time]);
    },
    dispatch(input) {
      if (!worker) throw new Error("Run a simulation first");
      return worker.call("dispatch", [input]);
    },
    exportTrace() {
      return worker!.call("trace");
    },
    dispose() {
      worker?.dispose();
      if (simWorker === worker) simWorker = undefined;
    },
  });
  return instance;
}
let simulator = makeSimulator();
let visualizer: ReturnType<typeof mountVisualizer>;
function attachSimulation() {
  visualizer = mountVisualizer(el("simulator"), simulator, {
    height: "560px",
    project: (state) => ({ devices: state.devices, range: state.range }),
    onSelect: (d) => {
      selected = Number(d.id);
      el<HTMLSelectElement>("input-device").value = String(selected);
      showDevice();
    },
    onMove: async (d, p) => {
      await simulator.dispatch({
        type: "move",
        device: Number(d.id),
        x: p.x,
        y: p.y,
      });
      status(
        "Movement recorded in this run; Export trace saves it for replay.",
      );
    },
  });
}
function showDevice() {
  const d = simulator.current?.state.devices.find(
    (d: any) => d.id === selected,
  );
  el("device-output").textContent = d
    ? JSON.stringify(d, null, 2)
    : "Select a device.";
}
function subscribeSimulation() {
  simulator.onFrame((f) => {
    showDevice();
    const problems = el("runtime-problems");
    problems.replaceChildren();
    for (const problem of runtimeProblems(f.state.devices)) {
      const row = document.createElement("button");
      row.className = "runtime-problem";
      row.textContent = problem.name + ": " + problem.problem;
      row.onclick = () => {
        selected = problem.id;
        el<HTMLSelectElement>("input-device").value = String(selected);
        showDevice();
      };
      problems.append(row);
    }
    for (const warning of renderWarnings(f.state.devices)) {
      const row = document.createElement("button");
      row.className = "runtime-problem runtime-warning";
      row.textContent = "Warning · " + warning.name + ": " + warning.warning;
      row.onclick = () => {
        selected = warning.id;
        el<HTMLSelectElement>("input-device").value = String(selected);
        showDevice();
      };
      problems.append(row);
    }
    const select = el<HTMLSelectElement>("input-device");
    const options = f.state.devices.map((d: any) => ({
      id: String(d.id),
      name: d.name,
    }));
    if (
      select.options.length !== options.length ||
      options.some(
        (d: { id: string; name: string }, i: number) =>
          select.options[i]?.value !== d.id ||
          select.options[i]?.textContent !== d.name,
      )
    ) {
      select.replaceChildren();
      for (const d of options) {
        const o = document.createElement("option");
        o.value = d.id;
        o.textContent = d.name;
        select.append(o);
      }
      if (!options.some((d: { id: string }) => d.id === String(selected)))
        selected = 0;
      select.value = String(selected);
    }
  });
  simulator.onError((e) => status(String(e), true));
}
attachSimulation();
subscribeSimulation();
el<HTMLSelectElement>("input-device").onchange = () => {
  selected = Number(el<HTMLSelectElement>("input-device").value);
  showDevice();
};
/** What the compiler needs, as its worker can load nothing (simulator/isolated.js). */
let assets: Promise<CompilerAssets> | undefined;
interface CompilerAssets {
  script: string;
  engine: string;
  engineWasm: ArrayBuffer;
  esbuildWasm: ArrayBuffer;
  z3Script: string;
  z3Wasm: ArrayBuffer;
}
async function get(name: string) {
  const reply = await fetch(
    new URL(name, new URL(import.meta.env.BASE_URL, location.href)),
  );
  if (!reply.ok) throw new Error(`Cannot load ${name}: ${reply.status}`);
  return reply;
}
function text(name: string) {
  return get(name).then((reply) => reply.text());
}
function bytes(name: string) {
  return get(name).then((reply) => reply.arrayBuffer());
}
function compilerAssets() {
  return (assets ??= Promise.all([
    text("compiler/compiler.js"),
    text("wasm/tet_simulator.js"),
    bytes("wasm/tet_simulator.wasm"),
    bytes("compiler/esbuild.wasm"),
    text("compiler/z3-built.js"),
    bytes("compiler/z3-built.wasm"),
  ]).then(
    ([script, engine, engineWasm, esbuildWasm, z3Script, z3Wasm]) => ({
      script,
      engine,
      engineWasm,
      esbuildWasm,
      z3Script,
      z3Wasm,
    }),
    (error) => {
      assets = undefined;
      throw error;
    },
  ));
}
/** What the bar says of a build that succeeded: with how many warnings, if it has any. */
function builtText() {
  const n = builtProblems.filter((item) => item.severity === "warning").length;
  return n ? say(n === 1 ? "builtWarning" : "builtWarnings", { n: String(n) }) : "";
}
/** The problems shown last, for an agent whose game did not run. */
let shownProblems: BuildDiagnostic[] = [];
async function showProblems(all: BuildDiagnostic[]) {
  const rank = { error: 0, warning: 1, info: 2 };
  const diagnostics = [...all].sort((a, b) => rank[a.severity] - rank[b.severity]);
  shownProblems = diagnostics;
  if (diagnostics.length)
    el("diagnostics").textContent =
      `${diagnostics.length} problem(s). Select one to open its source.`;
  renderBuildDiagnostics(
    el("build-problems"),
    diagnostics,
    project.files,
    workbench.openFile,
    (e) => status(String(e), true),
  );
  await workbench.setDiagnostics(diagnostics);
}
/** Lists a mistake that showed only as the game was played, at the first `word` in `file`, or at the line of players.ts its message says. */
async function addProblem({ file, word, message }: { file?: string; word?: string; message: string }) {
  const threw = /players\.ts, line (\d+): /.exec(message);
  const text = file ? (project.files[file] ?? "") : "";
  const at = word ? [`"${word}"`, `'${word}'`, `\`${word}\``].map((one) => text.indexOf(one)).find((n) => n >= 0) : undefined;
  const before = text.slice(0, at ?? 0).split("\n");
  await showProblems([
    ...shownProblems,
    {
      file: file ?? (threw ? "players.ts" : undefined),
      line: threw ? Number(threw[1]) : before.length,
      column: threw ? 1 : before.at(-1)!.length + 1,
      length: word ? word.length + 2 : 1,
      severity: "error",
      code: "",
      message,
    },
  ]);
}
type Built = { ok: boolean; diagnostics: BuildDiagnostic[]; error?: string } | undefined;
/**
 * Builds the project: whether it built, with the diagnostics; undefined while something else runs. An agent's build (`byAgent`) gives the
 * real root's page nothing (docs/tet.md#agents-in-the-app). With real devices, a build that the root would not play, as it holds another
 * build of that revision or a newer one, takes the revision it needs: `game.build.json` is raised to it, and the project is built again
 * (docs/app.md#build-and-run).
 */
async function build(byAgent = false): Promise<Built> {
  const real = !byAgent && app.target() === "real";
  let result = await compile(!real && !byAgent);
  if (!real || !result?.ok) return result;
  if (await raiseRevision()) result = await compile(false);
  if (result?.ok) void app.built(builtSetups).catch((e) => status(String(e), true));
  return result;
}
/** Raises `revision` in `game.build.json` to what the real root needs to play the newest build; whether it did. */
async function raiseRevision() {
  let needed: number | null;
  try {
    needed = await app.neededRevision(hexOf(packageBytes!));
  } catch (e) {
    status(String(e), true);
    return false;
  }
  if (!needed) return false;
  await workbench.writeFile("game.build.json", withRevision(project.files["game.build.json"] ?? '{"name":"studio-game"}', needed));
  project = await workbench.flush();
  status(`game.build.json now has revision ${needed}: the root holds another build of the game of its revision or a newer one.`);
  return true;
}
/** Builds the project, as `build` does; `give` gives the build's setups to the real root's page. */
async function compile(give: boolean): Promise<Built> {
  if (busy) return;
  busy = true;
  controls();
  el("diagnostics").textContent = "Building and verifying game…";
  buildState("building");
  el("build-problems").replaceChildren();
  await workbench.setDiagnostics([]);
  try {
    await scenarioEditor?.flush();
    project = await workbench.flush();
    const snapshot = structuredClone(project.files),
      source = sources();
    compiler?.dispose();
    const { script, ...assets } = await compilerAssets();
    compiler = new WorkerClient(new IsolatedWorker(script));
    const r = await compiler.call("build", [snapshot, assets]);
    const diagnostics = (r.diagnostics ?? []).map(normalizeDiagnostic);
    el("diagnostics").textContent = "Build and verification completed.";
    await showProblems(diagnostics);
    // Revalidate edits made while the compiler worker was running.
    project = await workbench.flush();
    if (r.packageBytes) {
      packageBytes = new Uint8Array(r.packageBytes);
      builtName = r.metadata?.name ?? "studio-game";
      builtSetups = (r.setups ?? []).map(
        ({ file: _, ...setup }: { file?: string; number: number }) => setup,
      );
      builtSources = source;
      fieldNames = r.names ?? "";
      rowKeys = keysOfRows(r.metadata);
      builtMetadata = r.metadata;
      scenarioEditor?.setClasses(
        (r.metadata?.classes ?? []).map((c: any) => c.name),
      );
      // A setup changed in the Editor drops what Prepare changed in it (docs/app.md).
      void app.built(builtSetups, give).catch((e) => status(String(e), true));
      // What takes the package's bytes, as `tet build` prints it (docs/compiler.md#package-size).
      el("diagnostics").textContent +=
        `\n${r.sizes ? formatSizes(r.sizes) : `Package: ${packageBytes.length} bytes.`}\nReady to simulate or export.`;
      el("dirty").textContent =
        sources() === builtSources ? "Built source" : "Source changed";
    } else {
      packageBytes = undefined;
      faulty("Build failed. See the problems under the code.");
    }
    builtProblems = r.packageBytes ? diagnostics : [];
    if (r.packageBytes) mended();
    buildState(r.packageBytes ? "built" : "failed", r.packageBytes ? builtText() : "");
    return { ok: !!r.packageBytes, diagnostics };
  } catch (e) {
    packageBytes = undefined;
    el("diagnostics").textContent = String(e);
    faulty("Compiler failed. Fix the source or build again to restart.");
    buildState("failed");
    return { ok: false, diagnostics: [], error: String(e) };
  } finally {
    busy = false;
    controls();
  }
}
/**
 * Build and run: builds the project if it changed, and runs it on the target, the simulated devices with their simulated players, or the
 * real root (docs/app.md#build-and-run). In an agent session, its own game runs anew (`runSession`).
 */
async function play(): Promise<boolean> {
  if (session) return runSession();
  const on = app.target();
  if (busy || switching) return false;
  status("");
  el("diagnostics").textContent = "";
  await showProblems([]);
  project = await workbench.flush();
  if (!packageBytes || builtSources !== sources()) await build();
  // A build made before is raised too, if the real root would not play it.
  else if (on === "real" && (await raiseRevision())) await build();
  if (!packageBytes || builtSources !== sources()) return false;
  if (on === "real") {
    try {
      await app.run({ artifact: hexOf(packageBytes), setups: builtSetups, names: await namesTable(packageBytes, fieldNames) });
    } catch (e) {
      status(String(e), true);
      return false;
    }
    return true;
  }
  try {
    await scenarioEditor?.flush();
    project = await workbench.flush();
    const bytes = packageBytes,
      values = valuesOf(fieldNames),
      buttons = buttonsOf(project.files),
      source = project.files["players.ts"];
    const players = source
      ? await compiler!.call("players", [
          source,
          {
            values: [...new Set([...values.values()].flat())],
            buttons: [
              ...new Set(
                Object.values(buttons).flatMap((types) =>
                  Object.values(types).flatMap((b) => [...b.held, ...b.pressed]),
                ),
              ),
            ],
          },
        ])
      : { diagnostics: [], code: "", lines: [] };
    // A device's values in scenario.json are its setup row's: its fields', and the setup keys of its class, as the router a name gives.
    const allowed = new Map([...values].map(([name, own]) => [name, [...new Set([...own, ...(rowKeys.get(name) ?? [])])]]));
    const mistakes: BuildDiagnostic[] = [
      ...scenarioMistakes(project.files["scenario.json"], allowed),
      ...players.diagnostics.map(normalizeDiagnostic),
    ];
    // What the build said stays with them: a warning would go unseen if ▶ took it away.
    await showProblems([...builtProblems, ...mistakes]);
    if (mistakes.some((item) => item.severity === "error")) {
      faulty("The game cannot be played yet. See the problems.");
      buildState("failed");
      return false;
    }
    // A scenario that was mended needs no build, which would say that all is well again.
    mended();
    buildState("built", builtText());
    const game = {
      name: project.name,
      hex: hexOf(bytes),
      names: await namesTable(bytes, fieldNames),
      buttons,
      scenario: played(project.files["scenario.json"]),
      players: players.code,
      lines: players.lines,
      setups: builtSetups,
    };
    app.simulate(game);
    return true;
  } catch (e) {
    el("diagnostics").textContent = String(e);
    status(String(e), true);
    return false;
  }
}
button("play").onclick = () => void play();
button("stage-run").onclick = () => void play();
/**
 * scenario.json as the simulator plays it: each device with an identifier gets the values the setup tool works out from the built
 * game's metadata, a router's place in its list and its graph's links, as `tet test` gives them (docs/tutorial.md#scenariojson).
 */
function played(text: string) {
  const scenario = JSON.parse(text);
  try {
    return builtMetadata && Array.isArray(scenario?.devices) ? scenarioValues(builtMetadata, scenario) : scenario;
  } catch (e) {
    throw new Error(`scenario.json: ${e instanceof Error ? e.message : e}`);
  }
}
function hexOf(bytes: Uint8Array) {
  return Array.from(bytes, (b) => b.toString(16).padStart(2, "0")).join("");
}
button("run").onclick = async () => {
  if (busy) return;
  busy = true;
  controls();
  for (const id of ["start", "pause", "send-input", "trace"])
    button(id).disabled = true;
  status("Loading simulation…");
  try {
    await scenarioEditor?.flush();
    project = await workbench.flush();
    if (!packageBytes || builtSources !== sources())
      throw new Error("Build the current source before running.");
    const scenario = played(project.files["scenario.json"]);
    const hex = Array.from(packageBytes!, (b) =>
      b.toString(16).padStart(2, "0"),
    ).join("");
    await simulator.load({ hex, scenario });
    for (const id of ["start", "pause", "send-input", "trace"])
      button(id).disabled = false;
    status(
      "Session created. Play advances the scenario; Start game changes its runtime state.",
    );
  } catch (e) {
    status(String(e), true);
  } finally {
    busy = false;
    controls();
    for (const id of ["start", "pause", "send-input", "trace"])
      button(id).disabled = !simWorker;
  }
};
for (const name of ["start", "pause"])
  button(name).onclick = () =>
    void simulator
      .dispatch({ type: "command", name })
      .catch((e) => status(e.message, true));
button("send-input").onclick = () =>
  void simulator
    .dispatch({
      type: "input",
      device: Number(el<HTMLSelectElement>("input-device").value),
      name: el<HTMLInputElement>("input-event").value,
    })
    .catch((e) => status(e.message, true));
el<HTMLInputElement>("input-event").value = "discover";
button("trace").onclick = () =>
  void simulator
    .exportTrace()
    .then((t) => download("simulation.trace.json", JSON.stringify(t, null, 2)))
    .catch((e) => status(e.message, true));
async function exportPackage() {
  try {
    project = await workbench.flush();
    if (!packageBytes || sources() !== builtSources)
      throw new Error("Build the current source before exporting a package.");
    // The game, its names and its setups, as `tet build` writes them: what the admin page installs and loads.
    download(
      builtName + ".tet",
      packageBytes.slice().buffer,
      "application/octet-stream",
    );
    const names = await namesTable(packageBytes, fieldNames);
    if (names) download(`${builtName}-names.txt`, names);
    for (const setup of builtSetups)
      download(
        `${builtName}-setup-${setup.number}.json`,
        JSON.stringify(setup, null, 2) + "\n",
      );
  } catch (e) {
    status(String(e), true);
  }
}
/**
 * The built game as a bundle, one file (docs/setups.md#bundles): the game alone, or with its setups, of which the first is made ready
 * where it is opened.
 */
async function exportBundle(withSetups: boolean) {
  try {
    project = await workbench.flush();
    if (!packageBytes || sources() !== builtSources)
      throw new Error("Build the current source before exporting a bundle.");
    const setups = withSetups ? readyFirst(builtSetups as NonNullable<Parameters<typeof writeBundle>[0]["setups"]>) : [];
    download(builtName + ".tet-bundle", writeBundle({ game: packageBytes, setups, names: await namesTable(packageBytes, fieldNames) }));
  } catch (e) {
    status(String(e), true);
  }
}
/** Opens a bundle on the target: its root installs the game, takes its setups and makes ready those that were (docs/setups.md#bundles). */
el<HTMLInputElement>("open-bundle-file").onchange = async (e) => {
  const input = e.target as HTMLInputElement, file = input.files?.[0];
  input.value = "";
  if (!file) return;
  try {
    if (file.size > bundleLimit) throw bundleTooLarge();
    await app.openBundle(await file.text());
  } catch (e) {
    status(String(e), true);
  }
};
async function exportProject() {
  try {
    project = await workbench.flush();
    download("bricks-project.json", JSON.stringify(project, null, 2));
  } catch (e) {
    status(String(e), true);
  }
}
el<HTMLInputElement>("import-project").onchange = async (e) => {
  try {
    const file = (e.target as HTMLInputElement).files?.[0];
    if (!file) return;
    if (file.size > 3 * 1024 * 1024)
      throw new Error("Project file is too large");
    const p = validateProject(JSON.parse(await file.text()));
    if (
      confirm(
        "Import this as a separate project? Your current project will be kept.",
      )
    ) {
      if (storageBlocked) await activateProject(await library.recover(p));
      else {
        await flushAndSave();
        await activateProject(await library.create(p));
      }
    }
  } catch (e) {
    status(String(e), true);
  } finally {
    el<HTMLInputElement>("import-project").value = "";
  }
};
// An example as it was, beside whatever else is open: as made before, or made anew. In the folder of `tet studio`, which is the one
// project, the example's files take the place of the game's, after a question; what the folder has for editors and agents stays.
async function openExample(made: () => Project) {
  try {
    const example = made();
    if (disk) {
      if (!confirm(`Copy the example ${example.name} into this folder? Its game's files are replaced by the example's.`)) return;
      await flushAndSave();
      const files = { ...example.files };
      for (const name of folderOwn) if (Object.hasOwn(project.files, name)) files[name] = project.files[name];
      await persist(projectId!, validateProject({ ...project, active: example.active, files }));
      await activateProject((await library.current())!);
      status(`The example ${example.name} is in this folder now.`);
      return;
    }
    if (storageBlocked) {
      await activateProject(await library.recover(example));
      return;
    }
    const found = (await library.list()).find(
      (p) => p.name === example.name && !p.archived,
    );
    if (found && found.id === projectId) return;
    await flushAndSave();
    await activateProject(
      found ? await library.read(found.id) : await library.create(example),
    );
  } catch (e) {
    status(String(e), true);
  }
}
/** What `tet init` gives a folder for editors and agents, which an example copied into it leaves as it is. */
const folderOwn = ["tsconfig.json", "authoring.d.ts", "schwi.d.ts", "verification/model.ts"];
/** File → Save: what autosave would write in a moment, now. */
async function saveNow() {
  try {
    await flushAndSave();
  } catch (e) {
    status(String(e), true);
  }
}
/** File → Save as…: a copy of the project under another name, which stays open. */
async function saveAs() {
  try {
    const name = prompt("Save the project as", project.name + " copy")?.trim();
    if (!name) return;
    await flushAndSave();
    await activateProject(await library.create({ ...project, name }));
  } catch (e) {
    status(String(e), true);
  }
}
async function openRecent(): Promise<MenuEntry[]> {
  if (disk) return [];
  return (await library.list())
    .filter((p) => p.id !== projectId)
    .slice(0, 10)
    .map((p) => ({
      label: p.name,
      data: { project: p.id },
      enabled: idle,
      run: () =>
        void (async () => {
          await flushAndSave();
          await activateProject(await library.read(p.id));
        })().catch((e) => status(String(e), true)),
    }));
}
async function flushAndSave() {
  clearTimeout(saveTimer);
  await scenarioEditor?.flush();
  project = await workbench.flush();
  if (storageBlocked || !projectId)
    throw new Error(
      "Project storage is unavailable; export your edits before recovering storage.",
    );
  const revision = ++saveRevision;
  await persist(projectId, project);
  if (revision === saveRevision) {
    savedRevision = revision;
    savedContent = onDisk(project);
    saidOfDisk(savedMessage);
  }
  return project;
}
async function activateProject(record: StoredProject) {
  if (busy || switching)
    throw new Error("Wait for the current operation to finish");
  const previous = projectId,
    previousProject = structuredClone(project);
  switching = true;
  controls();
  el("editor").inert = true;
  el("files").inert = true;
  el("scenario-editor").inert = true;
  try {
    clearTimeout(saveTimer);
    await writes;
    await workbench.replace(record.project);
    await library.open(record.id);
    projectId = record.id;
    storageBlocked = false;
    if (disk) {
      // What opens is what the folder holds: nothing of it is to be saved, and what was not saved before is given up.
      savedRevision = saveRevision;
      savedContent = onDisk(record.project);
      saidOfDisk(savedMessage);
    }
    builtProblems = [];
    packageBytes = undefined;
    builtSources = "";
    compiler?.dispose();
    compiler = undefined;
    visualizer.destroy();
    simulator.dispose();
    simWorker?.dispose();
    simWorker = undefined;
    simulator = makeSimulator();
    attachSimulation();
    subscribeSimulation();
    app.close();
    selected = 0;
    for (const id of ["start", "pause", "send-input", "trace"])
      button(id).disabled = true;
    el("runtime-problems").replaceChildren();
    el("device-output").textContent = "Select a device on the map.";
    el<HTMLSelectElement>("input-device").replaceChildren();
    await workbench.setDiagnostics([]);
    el("build-problems").replaceChildren();
    el("diagnostics").textContent =
      "Press ▶ Build and run (F5) to play the game.";
    el("project-name").textContent = project.name;
    el("dirty").textContent = "Source changed";
    scenarioEditor?.setClasses([]);
    scenarioEditor?.sync();
    status("Project opened. Build it to start a new simulation.");
  } catch (e) {
    try {
      await workbench.replace(previousProject);
      if (previous) await library.open(previous);
      projectId = previous;
    } catch (recovery) {
      storageBlocked = true;
      status(
        "Project switch failed and could not restore storage: " +
          String(recovery),
        true,
      );
    }
    throw e;
  } finally {
    switching = false;
    el("editor").inert = false;
    el("files").inert = false;
    el("scenario-editor").inert = false;
    controls();
  }
  save();
}
const projectsDialog = mountProjectLibrary(library, {
  currentId: () => projectId,
  flush: flushAndSave,
  activate: activateProject,
  available: () => !busy && !switching,
  onError: (e) => status(String(e), true),
});
scenarioEditor = mountScenarioEditor(el("scenario-editor"), {
  read: () => project.files["scenario.json"],
  write: async (text) => {
    if (switching) throw new Error("Wait for the current operation to finish");
    await workbench.writeFile("scenario.json", text);
    project = await workbench.flush();
  },
  onError: (e) => status(String(e), true),
});
window.addEventListener("beforeunload", (event) => {
  if (saveRevision !== savedRevision) {
    event.preventDefault();
    event.returnValue = "";
  }
});
window.addEventListener("pagehide", () => {
  simulator.dispose();
  compiler?.dispose();
  void deployment?.dispose();
});

deployment = mountDeployment(el("deployment"), {
  hasArtifact: () =>
    !busy && !switching && !!packageBytes && sources() === builtSources,
  getArtifact: async () => {
    if (busy || switching)
      throw new Error("Wait for the current operation to finish");
    project = await workbench.flush();
    return packageBytes && sources() === builtSources
      ? packageBytes.slice()
      : null;
  },
});

// Poll only while idle. Never overwrite dirty editor buffers with external edits.
/** File → Reload from disk, in a local workspace. */
async function reloadFromDisk() {
  if (busy || switching) return;
  if (
    unsaved() &&
    !confirm(
      "Discard unsaved browser edits and reload disk files? Export first to keep them.",
    )
  )
    return;
  try {
    clearTimeout(saveTimer);
    // A rejected stale save must not poison the explicit recovery operation.
    writes = writes.catch(() => {});
    await writes;
    await activateProject((await library.current())!);
  } catch (e) {
    storageBlocked = true;
    status(String(e), true);
  }
}
if (disk) {
  document.title = "Tet · local workspace";
  saidOfDisk(savedMessage);
  let checking = false,
    away = false;
  setInterval(async () => {
    if (checking || busy || switching) return;
    checking = true;
    try {
      const changed = await disk.changed();
      if (changed && unsaved())
        saidOfDisk("Your edits are not saved: files changed on disk too. File → Export project file keeps yours; only then Reload from disk, which drops them.", true);
      else if (changed) saidOfDisk("Files changed on disk. File → Reload from disk shows them.");
      // tet studio is there again: what was typed meanwhile is saved now.
      else if (away && unsaved()) save();
      else if (away) saidOfDisk(savedMessage);
      away = false;
    } catch (e) {
      away = true;
      saidOfDisk(
        e instanceof TypeError
          ? document.body.dataset.session
            ? `The agent's session has ended${unsaved() ? ", and your edits are not saved" : ""}.`
            : `tet studio does not answer${unsaved() ? ", and your edits are not saved" : ""}. Start it again in the game's folder: this page then goes on.`
          : e instanceof Error ? e.message : String(e),
        true,
      );
    } finally {
      checking = false;
    }
  }, 2000);
}

/** Asks the agent session that serves the page `path` of `/api/tet/session/`, with `body`: its answer, or an error. */
async function sessionRequest(path: string, body: unknown = {}) {
  const reply = await fetch("/api/tet/session/" + path, {
    method: "POST",
    headers: { Authorization: "Bearer " + disk!.token, "Content-Type": "application/json" },
    body: JSON.stringify(body),
  });
  const value = await reply.json().catch(() => ({}));
  if (!reply.ok) throw new Error(value.error ?? "The session answered " + reply.status);
  return value;
}
type Watched = { name: string; run: number; game: Omit<SimulatedGame, "hex" | "names" | "players" | "lines"> | null; ended?: string };
/**
 * The agent session that serves the page (docs/tet.md#agents-in-the-app): its game runs in `tet studio --session`, and the page watches
 * it and plays along, whatever runs it, an agent or ▶ here. Undefined in the person's own `tet studio` and on the site.
 */
const session: Watched | undefined = disk ? await sessionRequest("watch").catch(() => undefined) : undefined;
/** Shows the session's simulation that runs now, if the page shows another. */
async function watchSession() {
  const now: Watched = await sessionRequest("watch");
  if (now.ended && now.ended !== session!.ended) status(now.ended, true);
  session!.ended = now.ended;
  if (!now.game || now.run === watching) return;
  watching = now.run;
  app.simulate({ ...now.game, hex: "", names: "", players: "", lines: [], session: { token: disk!.token, run: now.run } });
}
let watching = 0;
/** ▶ in an agent session: the session builds the files on disk and runs them anew; the page shows what it says, then the game. */
async function runSession(): Promise<boolean> {
  if (busy || switching) return false;
  busy = true;
  controls();
  status("Building and running in the session…");
  await showProblems([]);
  try {
    await flushAndSave();
    buildState("building");
    const { result } = await sessionRequest("run");
    await showProblems((result.diagnostics ?? []).map(normalizeDiagnostic));
    if (result.ok === false) {
      status(result.error ?? "Build failed. See diagnostics.", true);
      buildState("failed");
      return false;
    }
    buildState("");
    status("");
    await watchSession();
    return true;
  } catch (e) {
    status(String(e instanceof Error ? e.message : e), true);
    buildState("failed", String(e instanceof Error ? e.message : e));
    return false;
  } finally {
    busy = false;
    controls();
  }
}
/** Takes what changed on disk, as an agent edits the files there; edits of the Editor that are not on disk yet stop it. */
async function fromDisk() {
  if (!disk || !(await disk.changed())) return;
  if (saveRevision !== savedRevision)
    throw new Error("The Editor has edits that are not on disk yet: ask the person to save them (File → Save)");
  await activateProject((await library.current())!);
}
/** The simulation's agent, once it has loaded; else why not. */
async function loaded() {
  const agent = await app.simulator(120000);
  if (!agent) throw new Error(lastError || "The simulation did not load");
  return agent;
}
/**
 * What an agent asks of the person's own session, when it is told to act there (docs/tet.md#agents-in-the-app): builds, runs on
 * simulated devices, and what the simulation's page does (`tetSimulator.agent`, studio/simulator/agent.js). A run while the page shows
 * real devices is refused, unless the agent says it may switch the page to simulated devices (`switchTarget`).
 */
async function agentAnswer(method: string, args: Record<string, unknown>): Promise<unknown> {
  if (method === "build" || method === "run") {
    if (method === "run" && app.target() === "real") {
      if (args.switchTarget !== true)
        throw new Error("The person's page shows real devices, where a game may be live: a run switches it to simulated devices. Pass switchTarget: true only if the person asked for that, or leave session out to play in your own session.");
      await app.setTarget("simulated");
    }
    await fromDisk();
    lastError = "";
    const built = await build(true);
    if (!built) throw new Error("The app is busy: try again in a moment");
    if (method === "build" || !built.ok) return built;
    if (!(await play()))
      throw new Error([lastError || "The game did not run", ...shownProblems.map((p) => `${p.file ?? ""}:${p.line ?? ""} ${p.message}`)].join("\n"));
    return (await loaded()).state({});
  }
  // A device that the simulation does not have: a new simulation of the same game, with it.
  if (method === "add" && args.className !== undefined) {
    const game = app.game();
    if (!game || !(await app.simulator())) throw new Error("No simulation runs: run one first (simulator_run)");
    const scenario = game.scenario as { devices: unknown[] };
    const { name, className, x, y, player, values } = args;
    app.simulate({ ...game, scenario: { ...scenario, devices: [...scenario.devices,
      { name, className, x, y, ...(player !== undefined && { player }), ...(values !== undefined && { values }) }] } });
    return (await loaded()).state({});
  }
  const agent = await app.simulator();
  if (!agent) throw new Error("No simulation runs: run one first (simulator_run)");
  if (!Object.hasOwn(agent, method)) throw new Error("The simulator cannot " + method);
  return agent[method](args);
}
// The person's own page takes an agent's requests, for an agent told to act on the person's session.
if (disk && !session) connectAgent(disk.token, agentAnswer);
if (session) {
  document.title = `Tet · ${session.name} session`;
  // Marked as the agent's, in the bar, by its colour, a robot and the session's name: not the person's own page.
  const mark = el("session-mark"), named = () => {
    mark.querySelector("span")!.textContent = say("agentShort", { name: session.name });
    mark.title = say("agentSession", { name: session.name });
    mark.setAttribute("aria-label", mark.title);
  };
  document.body.dataset.session = session.name;
  mark.hidden = false;
  named();
  window.addEventListener("storage", named);
  setInterval(() => void watchSession().catch(() => {}), 1000);
  void watchSession().catch(() => {});
}

/** View's panels: shown, and in sight once shown. */
function panel(id: string): MenuEntry {
  const details = el<HTMLDetailsElement>(id);
  return {
    label: details.querySelector("summary")!.textContent!,
    id: "view-" + id,
    checked: () => details.open,
    run: () => {
      details.open = !details.open;
      if (details.open) details.scrollIntoView({ block: "nearest" });
      menu?.refresh();
    },
  };
}
const docs = (page: string) =>
  "https://github.com/Vzorek/tet/blob/main/docs/" + page;
const editing = () => workbench.hasEditor();
/** Edit's commands are the editor's own, on the open file, with its own keys. */
const editorCommand = (label: string, shortcut: string, action: string) => ({
  label,
  id: label.toLowerCase(),
  shortcut,
  editorKeys: true,
  enabled: editing,
  run: () => void workbench.editorAction(action),
});
const browserLibrary = () => !disk;
menu = mountMenuBar(el("menu"), [
  {
    label: "File",
    items: [
      {
        label: "New project…",
        id: "new-project",
        visible: browserLibrary,
        enabled: idle,
        run: () => projectsDialog.show(true),
      },
      {
        label: "Open project…",
        id: "open-project",
        shortcut: "Ctrl+O",
        title: "The projects on this browser: open, duplicate, archive",
        visible: browserLibrary,
        enabled: idle,
        run: () => projectsDialog.show(),
      },
      {
        label: "Open project file…",
        id: "open-project-file",
        title: "A project file that Export project file wrote, as a project of its own",
        visible: browserLibrary,
        enabled: idle,
        run: () => el("import-project").click(),
      },
      {
        label: "Open recent",
        id: "open-recent",
        visible: browserLibrary,
        enabled: idle,
        submenu: openRecent,
      },
      {
        label: "Open example",
        id: "open-example",
        title: disk ? "Copies an example game into this folder, in place of the game's files" : "Opens an example game as a project of its own",
        enabled: idle,
        submenu: examples.map((example) => ({
          label: example.name,
          icon: example.icon,
          title: example.title,
          data: { example: example.id },
          enabled: idle,
          run: () => void openExample(example.project),
        })),
      },
      "separator",
      {
        label: "Save",
        id: "save",
        shortcut: "Ctrl+S",
        enabled: () => idle() && !storageBlocked && !!projectId,
        run: () => void saveNow(),
      },
      {
        label: "Save as…",
        id: "save-as",
        shortcut: "Ctrl+Shift+S",
        visible: browserLibrary,
        enabled: () => idle() && !storageBlocked,
        run: () => void saveAs(),
      },
      {
        label: "Reload from disk",
        id: "reload-disk",
        visible: () => !!disk,
        enabled: idle,
        run: () => void reloadFromDisk(),
      },
      {
        label: "Open bundle…",
        id: "open-bundle",
        title: "Installs a bundle's game on the target, takes its setups and makes ready those that were",
        enabled: idle,
        run: () => el("open-bundle-file").click(),
      },
      "separator",
      {
        label: "Export bundle",
        id: "export-bundle",
        title: "Downloads the built game as one file, for Prepare to open",
        enabled: built,
        submenu: [
          {
            label: "Game alone",
            id: "export-bundle-game",
            title: "The built game, without setups",
            enabled: built,
            run: () => void exportBundle(false),
          },
          {
            label: "Game and its setups",
            id: "export-bundle-setups",
            title: "The built game and its setups: where it is opened, the first is made ready",
            enabled: () => built() && builtSetups.length > 0,
            run: () => void exportBundle(true),
          },
        ],
      },
      {
        label: "Export package",
        id: "export-package",
        title: "Downloads the built game and its setups, for the admin page",
        enabled: built,
        run: () => void exportPackage(),
      },
      {
        label: "Export project file",
        id: "export-project",
        title: "Downloads the project's files as one file",
        run: () => void exportProject(),
      },
      "separator",
      {
        label: "Close editor",
        id: "close-editor",
        enabled: editing,
        run: () => void workbench.closeEditor(),
      },
    ],
  },
  {
    label: "Edit",
    items: [
      editorCommand("Undo", "Ctrl+Z", "undo"),
      editorCommand("Redo", "Ctrl+Y", "redo"),
      "separator",
      editorCommand("Find", "Ctrl+F", "actions.find"),
      editorCommand("Replace", "Ctrl+H", "editor.action.startFindReplaceAction"),
    ],
  },
  {
    label: "Build",
    items: [
      {
        label: "Build",
        id: "build-game",
        shortcut: "Ctrl+B",
        title: "Builds and verifies the game",
        enabled: idle,
        run: () => void build(),
      },
      {
        label: "Build and run",
        id: "build-and-run",
        shortcut: "F5",
        title: "Runs the game on the target, building it first if it changed",
        enabled: idle,
        run: () => void play(),
      },
      "separator",
      {
        label: "Simulated devices",
        id: "target-simulated",
        title: "Build and run runs the game on simulated devices, with simulated players",
        checked: () => app.target() === "simulated",
        run: () => el<HTMLButtonElement>("target-menu").querySelector<HTMLButtonElement>("[data-target=simulated]")!.click(),
      },
      {
        label: "Real devices",
        id: "target-real",
        title: "Build and run installs the game on the real root and starts a test session",
        checked: () => app.target() === "real",
        enabled: () => !el<HTMLButtonElement>("target-menu").querySelector<HTMLButtonElement>("[data-target=real]")!.disabled,
        run: () => el<HTMLButtonElement>("target-menu").querySelector<HTMLButtonElement>("[data-target=real]")!.click(),
      },
    ],
  },
  {
    label: "View",
    items: [
      {
        label: "Explorer",
        id: "view-files",
        checked: () => !el("main").classList.contains("files-hidden"),
        run: () => el("main").classList.toggle("files-hidden"),
      },
      {
        label: "Build & verification",
        id: "view-diagnostics",
        checked: () => !el("main").classList.contains("diagnostics-hidden"),
        run: () => el("main").classList.toggle("diagnostics-hidden"),
      },
      "separator",
      panel("scenario-panel"),
      panel("trace-panel"),
      panel("deployment-panel"),
    ],
  },
  {
    label: "Help",
    items: [
      { label: "Your first game", href: docs("tutorial.md") },
      { label: "Rules", href: docs("rules.md") },
      { label: "State", href: docs("state.md") },
      { label: "Screens and buttons", href: docs("screens.md") },
      { label: "Setups", href: docs("setups.md") },
      { label: "Build messages", href: docs("errors.md") },
      "separator",
      { label: "Running a game", href: docs("admin.md") },
      { label: "All documentation", href: docs("README.md") },
    ],
  },
], menuWord);
for (const id of ["scenario-panel", "trace-panel", "deployment-panel"])
  el(id).addEventListener("toggle", () => menu?.refresh());
button("build").onclick = () => void build();
// A failed build's problems: the Editor, with its list of them in sight.
button("build-state-open").onclick = () => {
  buildState("");
  app.setMode("editor");
  el("main").classList.remove("diagnostics-hidden");
  requestAnimationFrame(() => {
    el("build-problems").scrollIntoView({ block: "nearest" });
    el("build-problems").querySelector<HTMLElement>("button,a")?.focus();
  });
};
button("build-state-close").onclick = () => buildState("");
controls();
