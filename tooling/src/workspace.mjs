import {
  readdir,
  readFile,
  mkdir,
  writeFile,
  lstat,
  unlink,
  rmdir,
  realpath,
} from "node:fs/promises";
import { join, basename, resolve } from "node:path";
import { createHash } from "node:crypto";
import { validateProject, exampleProject } from "../dist/shared.mjs";
const ignored = new Set(["node_modules", ".git", ".tet"]);
/// What a project without `game.build.json` is built as: its name and revision.
export const defaultBuildFile = '{"name":"tet-game","revision":1}';
export async function readProject(root) {
  root = await realpath(root).catch((e) => {
    throw e.code === "ENOENT" ? Error("There is no folder " + root) : e;
  });
  if (!(await lstat(root)).isDirectory()) throw Error(root + " is a file, not a game's folder");
  const files = Object.create(null),
    directories = [];
  let bytes = 0;
  async function walk(dir, prefix = "") {
    for (const entry of (await readdir(dir, { withFileTypes: true })).sort(
      (a, b) => a.name.localeCompare(b.name),
    )) {
      if (ignored.has(entry.name) || entry.name.startsWith(".")) continue;
      const name = prefix + entry.name;
      if (entry.isSymbolicLink())
        throw Error("Project symlinks are unsupported: " + name);
      if (entry.isDirectory()) {
        directories.push(name);
        if (directories.length > 64)
          throw Error("Project exceeds 64 directories");
        await walk(join(dir, entry.name), name + "/");
      } else if (/\.(ts|json)$/.test(name)) {
        const info = await lstat(join(root, name));
        if (!info.isFile() || info.isSymbolicLink())
          throw Error("Project source must be a regular file: " + name);
        bytes += info.size;
        if (bytes > 2 * 1024 * 1024 || Object.keys(files).length >= 64)
          throw Error("Project exceeds size/file limits");
        files[name] = await readFile(join(root, name), "utf8");
      }
    }
  }
  await walk(root);
  if (!Object.keys(files).length)
    throw Error(`There is no game in ${root}: tet init <new folder> makes one to begin from`);
  const project = validateProject({
    version: 1,
    name: basename(root),
    active: "game.ts",
    files,
    directories,
  });
  return {
    project,
    revision: createHash("sha256")
      .update(JSON.stringify([project.files, project.directories]))
      .digest("hex"),
  };
}
export async function initProject(root) {
  try {
    await mkdir(root);
  } catch (e) {
    if (e.code !== "EEXIST") throw e;
    // An agent often starts in an empty folder, with settings of its own or a .git in it.
    const there = (await readdir(root)).filter(
      (name) => !name.startsWith(".") || name === ".mcp.json",
    );
    if (there.length)
      throw Error(`EEXIST: ${root} is not empty; it has ${there[0]}`);
  }
  const project = exampleProject();
  const title = basename(root);
  project.files["game.build.json"] = JSON.stringify(
    {
      name:
        title
          .normalize("NFD")
          .replace(/\p{M}/gu, "")
          .replace(/[^-a-zA-Z0-9_]+/g, "-")
          .replace(/^-+|-+$/g, "")
          .slice(0, 64) || "game",
      revision: 1,
    },
    null,
    2,
  );
  // What an agent reads when it begins to work here.
  const agents = await readFile(
    new URL("../dist/project-agents.md", import.meta.url),
    "utf8",
  );
  project.files["AGENTS.md"] = agents.replace("{{title}}", () => title);
  project.files["CLAUDE.md"] = "@AGENTS.md\n";
  project.files[".mcp.json"] =
    JSON.stringify(
      {
        mcpServers: {
          tet:
            // npm's commands are .cmd files on Windows, which only a shell can start.
            process.platform === "win32"
              ? { command: "cmd", args: ["/c", "tet", "mcp"] }
              : { command: "tet", args: ["mcp"] },
        },
      },
      null,
      2,
    ) + "\n";
  project.files["schwi.d.ts"] = await readFile(
    new URL("../dist/schwi.d.ts", import.meta.url),
    "utf8",
  );
  // Keep the installed SDK visible to ordinary editors and agents as well as Studio.
  project.files["authoring.d.ts"] = (
    await readFile(new URL("../dist/authoring.d.ts", import.meta.url), "utf8")
  ).replace("../verification/model.js", "./verification/model.js");
  project.files["verification/model.ts"] = await readFile(
    new URL("../dist/model.ts", import.meta.url),
    "utf8",
  );
  project.files["tsconfig.json"] = JSON.stringify(
    {
      compilerOptions: {
        target: "ES2022",
        module: "NodeNext",
        moduleResolution: "NodeNext",
        strict: true,
        noEmit: true,
        types: [],
        lib: ["ES2022"],
      },
      // Device adapters are checked each on its own.
      include: ["game.ts", "players.ts", "setup.ts", "setups/*.ts"],
    },
    null,
    2,
  );
  await mkdir(join(root, "verification"));
  project.files["expectations.json"] = JSON.stringify(
    [
      { device: 1, field: "shown", equals: "Playing · Discoveries: 1" },
      { device: 2, field: "shown", equals: "Playing · Discoveries: 1" },
      { action: 1, accepted: true },
    ],
    null,
    2,
  );
  for (const [name, text] of Object.entries(project.files))
    await writeFile(join(root, name), text, { flag: "wx" });
  return readProject(root);
}
export class Workspace {
  constructor(root) {
    this.root = resolve(root);
    this.queue = Promise.resolve();
  }
  read() {
    return readProject(this.root);
  }
  save(project, revision) {
    const run = this.queue
      .catch(() => {})
      .then(async () => {
        const lock = join(this.root, ".tet-write-lock");
        try {
          await mkdir(lock);
        } catch (e) {
          if (e.code === "EEXIST")
            throw Error(
              "Another TET process is saving. Retry after it completes; remove .tet-write-lock only after a crashed writer has stopped.",
            );
          throw e;
        }
        try {
          const next = validateProject(project),
            before = await this.read();
          for (const name of [
            ...Object.keys(next.files),
            ...next.directories,
          ]) {
            if (
              name
                .split("/")
                .some(
                  (part) =>
                    ignored.has(part.toLowerCase()) || part.startsWith("."),
                )
            ) {
              throw Error("Reserved project path: " + name);
            }
          }
          if (before.revision !== revision)
            throw Error(
              "Project changed on disk. Export your edits, then reload before saving.",
            );
          // All paths come from shared validation; existing symlinks were refused by read().
          for (const folder of next.directories)
            await mkdir(join(this.root, folder), { recursive: true });
          for (const [name, text] of Object.entries(next.files)) {
            if (before.project.files[name] !== text)
              await writeFile(join(this.root, name), text);
          }
          for (const name of Object.keys(before.project.files))
            if (!Object.hasOwn(next.files, name))
              await unlink(join(this.root, name));
          for (const dir of before.project.directories.sort(
            (a, b) => b.length - a.length,
          )) {
            if (!next.directories.includes(dir))
              await rmdir(join(this.root, dir)).catch((e) => {
                if (e.code !== "ENOTEMPTY") throw e;
              });
          }
          return await this.read();
        } finally {
          await rmdir(lock);
        }
      });
    this.queue = run;
    return run;
  }
}
