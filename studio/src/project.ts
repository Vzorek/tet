export interface Project {
  version: 1;
  name: string;
  files: Record<string, string>;
  active: string;
  directories?: string[];
}
const MAX_BYTES = 2 * 1024 * 1024;
export function validateProject(value: unknown): Project {
  const p = value as Project;
  if (
    !p ||
    p.version !== 1 ||
    typeof p.name !== "string" ||
    !p.name.trim() ||
    p.name.length > 100 ||
    !p.files ||
    typeof p.files !== "object" ||
    Array.isArray(p.files)
  )
    throw new Error("Invalid Studio project");
  const entries = Object.entries(p.files);
  if (!entries.length || entries.length > 64)
    throw new Error("A project needs 1–64 files");
  const files: Record<string, string> = Object.create(null);
  for (const [name, text] of entries) {
    if (
      !/^[a-zA-Z0-9_-][a-zA-Z0-9_./-]*\.(ts|json)$/.test(name) ||
      name.includes("..") ||
      name.includes("//") ||
      typeof text !== "string"
    )
      throw new Error("Invalid project file: " + name);
    files[name] = text;
  }
  const directories = p.directories ?? [];
  if (
    !Array.isArray(directories) ||
    directories.length > 64 ||
    directories.some(
      (d) =>
        typeof d !== "string" ||
        !d
          .split("/")
          .every(
            (part) =>
              /^[a-zA-Z0-9_-][a-zA-Z0-9_.-]*$/.test(part) &&
              !part.includes(".."),
          ),
    )
  )
    throw new Error("Invalid project folders");
  const folderNames = new Set<string>(directories);
  for (const path of [...Object.keys(files), ...directories]) {
    const parts = path.split("/");
    parts.pop();
    let parent = "";
    for (const part of parts) {
      if (!/^[a-zA-Z0-9_-][a-zA-Z0-9_.-]*$/.test(part) || part.includes(".."))
        throw new Error("Invalid project folders");
      parent = parent ? parent + "/" + part : part;
      if (Object.hasOwn(files, parent))
        throw new Error("File conflicts with folder: " + parent);
      folderNames.add(parent);
    }
  }
  if (folderNames.size > 64) throw new Error("Invalid project folders");
  if ([...folderNames].some((d) => Object.hasOwn(files, d)))
    throw new Error("File conflicts with folder");
  if (new TextEncoder().encode(JSON.stringify(files)).length > MAX_BYTES)
    throw new Error("Project exceeds 2 MiB");
  if (
    !Object.hasOwn(files, "game.ts") ||
    !Object.hasOwn(files, "scenario.json")
  )
    throw new Error("Project needs game.ts and scenario.json");
  return {
    version: 1,
    name: p.name,
    files,
    directories: [...folderNames],
    active: Object.hasOwn(files, p.active) ? p.active : "game.ts",
  };
}
function db(): Promise<IDBDatabase> {
  return new Promise((resolve, reject) => {
    const r = indexedDB.open("bricks-game-studio", 1);
    r.onupgradeneeded = () => r.result.createObjectStore("projects");
    r.onsuccess = () => resolve(r.result);
    r.onerror = () => reject(r.error);
  });
}
export async function loadProject(): Promise<Project | undefined> {
  const d = await db();
  try {
    return await new Promise((resolve, reject) => {
      const tx = d.transaction("projects");
      const r = tx.objectStore("projects").get("current");
      tx.oncomplete = () => {
        try {
          resolve(
            r.result === undefined ? undefined : validateProject(r.result),
          );
        } catch (e) {
          reject(e);
        }
      };
      tx.onerror = () => reject(tx.error);
    });
  } finally {
    d.close();
  }
}
let writes = Promise.resolve();
export async function saveProject(project: Project): Promise<void> {
  const copy = validateProject(structuredClone(project));
  const result = writes
    .catch(() => {})
    .then(async () => {
      const d = await db();
      try {
        await new Promise<void>((resolve, reject) => {
          const tx = d.transaction("projects", "readwrite");
          tx.objectStore("projects").put(copy, "current");
          tx.oncomplete = () => resolve();
          tx.onerror = () => reject(tx.error);
          tx.onabort = () =>
            reject(tx.error || new Error("Project save aborted"));
        });
      } finally {
        d.close();
      }
    });
  writes = result;
  return result;
}
export function exampleProject(): Project {
  return {
    version: 1,
    name: "Discovery trail",
    active: "game.ts",
    files: {
      "game.build.json": JSON.stringify(
        { name: "discovery-trail", revision: 1 },
        null,
        2,
      ),
      "game.ts": `import { definePackage, DeviceClass, object, local } from "./authoring.js";

export const player = new DeviceClass("player", {
  state: object({ discoveries: local.number({ min: 0, max: 100000 }, 0) }),
});
player.registerEvent("discover", player.state.discoveries.atMost(99999),
  player.state.discoveries.add(1));

export default definePackage({
  root: "partial",
  classes: [player],
  adapters: { player: { generic: "./player-generic.ts" } },
});
`,
      "player-generic.ts": `import { defineAdapter } from "./authoring.js";
import type { player } from "./game.js";

defineAdapter<typeof player>(game => ({
  input(event) {
    return event === "discover" ? game.events.discover() : undefined;
  },
  render(paused) {
    return (paused ? "Paused · " : "Playing · ") +
      "Discoveries: " + game.state.discoveries.get();
  },
}));
`,
      "scenario.json": JSON.stringify(
        {
          seed: 7,
          duration: 30000,
          range: 35,
          deliveryDelayMs: 2,
          devices: [
            { name: "Root", className: "", x: 0, y: 0 },
            { name: "Red player", className: "player", x: 15, y: 0 },
            { name: "Blue player", className: "player", x: 25, y: 15 },
          ],
          actions: [
            { time: 3000, type: "command", name: "start" },
            { time: 4500, type: "input", device: 1, name: "discover" },
            { time: 5500, type: "input", device: 2, name: "discover" },
          ],
        },
        null,
        2,
      ),
    },
  };
}
