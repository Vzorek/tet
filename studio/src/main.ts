import { diskProjectLibrary } from "./disk-project";
import { createProjectLibrary, type StoredProject } from "./project-library";
import { mountProjectLibrary } from "./projects-ui";
import { mountScenarioEditor } from "./scenario-editor";
import {
  normalizeDiagnostic,
  renderBuildDiagnostics,
  runtimeProblems,
} from "./diagnostics";
import { mountDeployment } from "./deployment";
import "./deployment.css";
import { createWorkbench } from "./workbench";
import { Simulator } from "../../schwi/web/src/core";
import { mountVisualizer } from "../../schwi/web/src/visualizer";
import { WorkerClient } from "./rpc";
import { exampleProject, validateProject, type Project } from "./project";
import "./style.css";
const el = <T extends HTMLElement = HTMLElement>(id: string) =>
  document.getElementById(id) as T;
const button = (id: string) => el<HTMLButtonElement>(id);
const status = (text: string, error = false) => {
  el("status").textContent = text;
  el("status").classList.toggle("error", error);
};
const download = (name: string, data: BlobPart, type = "application/json") => {
  const url = URL.createObjectURL(new Blob([data], { type }));
  const a = document.createElement("a");
  a.href = url;
  a.download = name;
  a.click();
  setTimeout(() => URL.revokeObjectURL(url), 1000);
};
let project: Project = exampleProject(),
  compiler: WorkerClient | undefined,
  simWorker: WorkerClient | undefined,
  packageBytes: Uint8Array | undefined,
  builtSources = "",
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
  storageBlocked = true;
  status("Saved project could not be loaded: " + String(e), true);
}
let saveTimer: ReturnType<typeof setTimeout> | undefined;
let saveRevision = 0,
  savedRevision = 0;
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
      Object.entries(project.files).filter(([p]) => p !== "scenario.json"),
    ),
  );
}
function controls() {
  deployment?.update();
  button("build").disabled = busy || switching;
  button("show-projects").disabled = !!disk || busy || switching;
  button("example").disabled = !!disk || busy || switching;
  el<HTMLInputElement>("import-project").disabled = !!disk || busy || switching;
  button("run").disabled = busy || !packageBytes || sources() !== builtSources;
  button("export-package").disabled =
    !packageBytes || sources() !== builtSources;
}
function save() {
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
          if (revision !== saveRevision) return;
          el("storage-status").textContent = savedMessage;
          el("storage-status").classList.remove("error");
        },
        (e) => {
          if (revision !== saveRevision) return;
          el("storage-status").textContent = "Save failed: " + e.message;
          el("storage-status").classList.add("error");
        },
      ),
    250,
  );
}
async function install(next: Project) {
  await workbench.replace(next);
  el("project-name").textContent = project.name;
  controls();
}
el("project-name").textContent = project.name;
function makeSimulator() {
  let worker: WorkerClient | undefined;
  const instance = new Simulator<any, any, any>({
    async load(input) {
      const next = new WorkerClient(
        new Worker(new URL("./simulation.worker.ts", import.meta.url), {
          type: "module",
        }),
        30000,
      );
      try {
        const frame = await next.call("load", [
          input.hex,
          input.scenario,
          new URL(
            "wasm/tet_simulator.js",
            new URL(import.meta.env.BASE_URL, location.href),
          ).href,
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
button("build").onclick = async () => {
  if (busy) return;
  busy = true;
  controls();
  el("diagnostics").textContent = "Building and verifying game…";
  el("build-problems").replaceChildren();
  await workbench.setDiagnostics([]);
  try {
    await scenarioEditor?.flush();
    project = await workbench.flush();
    const snapshot = structuredClone(project.files),
      source = sources();
    compiler?.dispose();
    compiler = new WorkerClient(
      new Worker(new URL("./compiler.worker.ts", import.meta.url), {
        type: "module",
      }),
    );
    const r = await compiler.call("build", [
      snapshot,
      new URL("compiler/", new URL(import.meta.env.BASE_URL, location.href))
        .href,
    ]);
    const diagnostics = (r.diagnostics ?? []).map(normalizeDiagnostic);
    el("diagnostics").textContent = diagnostics.length
      ? `${diagnostics.length} build problem(s). Select a problem to open its source.`
      : "Build and verification completed.";
    renderBuildDiagnostics(
      el("build-problems"),
      diagnostics,
      project.files,
      workbench.openFile,
      (e) => status(String(e), true),
    );
    await workbench.setDiagnostics(diagnostics);
    // Revalidate edits made while the compiler worker was running.
    project = await workbench.flush();
    if (r.packageBytes) {
      packageBytes = new Uint8Array(r.packageBytes);
      builtName = r.metadata?.name ?? "studio-game";
      builtSources = source;
      scenarioEditor?.setClasses(
        (r.metadata?.classes ?? []).map((c: any) => c.name),
      );
      el("diagnostics").textContent +=
        `\nPackage: ${packageBytes.length} bytes. Ready to simulate or export.`;
      el("dirty").textContent =
        sources() === builtSources ? "Built source" : "Source changed";
    } else {
      packageBytes = undefined;
      status("Build failed. See diagnostics.", true);
    }
  } catch (e) {
    packageBytes = undefined;
    el("diagnostics").textContent = String(e);
    status("Compiler failed. Fix the source or build again to restart.", true);
  } finally {
    busy = false;
    controls();
  }
};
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
    const scenario = JSON.parse(project.files["scenario.json"]);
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
button("export-package").onclick = async () => {
  try {
    project = await workbench.flush();
    if (!packageBytes || sources() !== builtSources)
      throw new Error("Build the current source before exporting a package.");
    download(
      builtName + ".tet-game",
      packageBytes.slice().buffer,
      "application/octet-stream",
    );
  } catch (e) {
    status(String(e), true);
  }
};
button("export-project").onclick = async () => {
  try {
    project = await workbench.flush();
    download("bricks-project.json", JSON.stringify(project, null, 2));
  } catch (e) {
    status(String(e), true);
  }
};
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
button("example").onclick = async () => {
  if (confirm("Replace the current project with the example?")) {
    packageBytes = undefined;
    try {
      if (storageBlocked)
        await activateProject(await library.recover(exampleProject()));
      else await install(exampleProject());
    } catch (e) {
      status(String(e), true);
    }
  }
};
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
    el("storage-status").textContent = savedMessage;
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
    selected = 0;
    for (const id of ["start", "pause", "send-input", "trace"])
      button(id).disabled = true;
    el("runtime-problems").replaceChildren();
    el("device-output").textContent = "Select a device on the map.";
    el<HTMLSelectElement>("input-device").replaceChildren();
    await workbench.setDiagnostics([]);
    el("build-problems").replaceChildren();
    el("diagnostics").textContent = "Open the example, then Build game.";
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
mountProjectLibrary(library, {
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
if (disk) {
  document.title = "TET Studio · local workspace";
  const reload = document.createElement("button");
  reload.textContent = "Reload from disk";
  reload.onclick = async () => {
    if (busy || switching) return;
    if (
      saveRevision !== savedRevision &&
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
  };
  el("storage-status").after(reload);
  let checking = false;
  setInterval(async () => {
    if (checking || busy || switching) return;
    checking = true;
    try {
      if (await disk.changed()) {
        el("storage-status").textContent =
          "Files changed on disk. Reload to see external edits.";
      }
    } catch (e) {
      el("storage-status").textContent = String(e);
    } finally {
      checking = false;
    }
  }, 2000);
}
