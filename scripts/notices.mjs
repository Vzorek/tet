#!/usr/bin/env node
/**
 * Writes the third-party notices of a build: every package that npm installed for production in a folder, and every source
 * that CMake fetched into a build directory (`_deps/<name>-src`), each with the licence files it carries
 * (docs/development.md#licences).
 *
 *     node scripts/notices.mjs OUT --title TEXT [--npm FOLDER]... [--deps BUILD]...
 *
 * Studio's build writes dist/THIRD-PARTY-NOTICES.txt with it (studio/package.json), which goes with Studio into the app and
 * into tet.tgz.
 */
import { existsSync } from "node:fs";
import { readdir, readFile, writeFile } from "node:fs/promises";
import { basename, join, resolve } from "node:path";
import { fileURLToPath } from "node:url";

const here = fileURLToPath(new URL("notices/", import.meta.url));
const licence = /^(licen[cs]e|copying|notice|thirdpartynotices)/i;
const rule = "=".repeat(78);

/** A folder's licence files, with their texts. */
async function licences(folder) {
  const names = (await readdir(folder, { withFileTypes: true })).filter(item => item.isFile() && licence.test(item.name)).map(item => item.name).sort();
  return Promise.all(names.map(async name => `--- ${name}\n\n${(await readFile(join(folder, name), "utf8")).replace(/\r\n/g, "\n").trim()}\n`));
}

/** Texts of packages that carry no licence file of their own, by the package names they cover. */
const kept = [
  {
    covers: name => name.startsWith("@codingame/") || name === "monaco-editor" || name === "vscode",
    title: "Visual Studio Code and monaco-vscode-api, which the @codingame/monaco-vscode-* packages (also as monaco-editor and vscode) are made of; "
      + "the codicons font in them is under Creative Commons Attribution 4.0",
    files: ["vscode.txt", "monaco-vscode-api.txt", "codicons.txt"],
  },
];

/** The notices, as text. */
export async function notices({ title, npm = [], deps = [] }) {
  const parts = [`Third-party software in ${title}\n\nTet itself is under the GNU General Public License, version 3 or later: `
    + "the LICENSE file of https://github.com/Vzorek/tet.\n"];
  const covered = new Set();

  for (const folder of npm) {
    const lock = JSON.parse(await readFile(join(folder, "package-lock.json"), "utf8"));
    for (const [path, entry] of Object.entries(lock.packages)) {
      if (!path || entry.dev || !path.includes("node_modules/")) continue;
      const directory = join(folder, path);
      if (!existsSync(directory)) throw Error(`${directory} is not installed: run npm ci in ${folder} first`);
      const meta = JSON.parse(await readFile(join(directory, "package.json"), "utf8"));
      const name = meta.name ?? path.split("node_modules/").at(-1), texts = await licences(directory);
      const repository = typeof meta.repository === "string" ? meta.repository : meta.repository?.url;
      const by = kept.find(group => group.covers(name));
      if (by) covered.add(by);
      parts.push(`\n${rule}\n${name} ${meta.version} (npm): ${meta.license ?? entry.license ?? "no licence stated"}\n`
        + (repository ? `${repository.replace(/^git\+/, "")}\n` : "")
        + (texts.length ? "\n" + texts.join("\n") : by ? "Its licence texts are below, with those of the packages it belongs with.\n" : "The package carries no licence file.\n"));
    }
  }

  for (const build of deps) {
    const fetched = join(build, "_deps");
    if (!existsSync(fetched)) throw Error(`${fetched} is missing: build ${build} first`);
    for (const source of (await readdir(fetched)).filter(name => name.endsWith("-src")).sort()) {
      const texts = await licences(join(fetched, source));
      parts.push(`\n${rule}\n${source.slice(0, -4)} (built from source into the WebAssembly)\n\n${texts.join("\n") || "No licence file.\n"}`);
    }
  }

  for (const group of covered) {
    const texts = await Promise.all(group.files.map(async name => `--- ${name}\n\n${(await readFile(join(here, name), "utf8")).trim()}\n`));
    parts.push(`\n${rule}\n${group.title}\n\n${texts.join("\n")}`);
  }
  return parts.join("");
}

if (process.argv[1] && resolve(process.argv[1]) === fileURLToPath(import.meta.url)) {
  const [out, ...rest] = process.argv.slice(2), options = { npm: [], deps: [] };
  for (let i = 0; i < rest.length; i += 2) {
    const [flag, value] = [rest[i], rest[i + 1]];
    if (flag === "--title") options.title = value;
    else if (flag === "--npm" || flag === "--deps") options[flag.slice(2)].push(resolve(value));
    else throw Error(`usage: notices.mjs OUT --title TEXT [--npm FOLDER]... [--deps BUILD]... (not ${flag})`);
  }
  if (!out || !options.title) throw Error("usage: notices.mjs OUT --title TEXT [--npm FOLDER]... [--deps BUILD]...");
  await writeFile(out, await notices(options));
  console.log(`${basename(out)}: ${options.npm.length} npm folders, ${options.deps.length} builds`);
}
