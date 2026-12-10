// Writes dist/hosted-files.txt, the list of files a host may serve for Studio.
// The admin service (studio_asset in admin/src/server.cpp) serves exactly these
// paths with these types, so the list always matches what this build produced.
import { readdir, writeFile } from "node:fs/promises";
import { join, relative, resolve, sep } from "node:path";
import type { Plugin } from "vite";

export const manifestName = "hosted-files.txt";

// Every file type Studio's build emits. An unknown extension fails the build
// instead of producing a file that hosts would silently refuse.
const types: Record<string, string> = {
  ".html": "text/html; charset=utf-8",
  ".js": "text/javascript",
  ".css": "text/css",
  ".wasm": "application/wasm",
  ".json": "application/json",
  ".code-snippets": "application/json",
  ".png": "image/png",
  ".ttf": "font/ttf",
  ".woff": "font/woff",
  ".woff2": "font/woff2",
};

async function files(directory: string): Promise<string[]> {
  const result: string[] = [];
  for (const entry of await readdir(directory, { withFileTypes: true })) {
    const path = join(directory, entry.name);
    if (entry.isDirectory()) result.push(...(await files(path)));
    else result.push(path);
  }

  return result;
}

export async function writeManifest(outDir: string) {
  const lines: string[] = [];
  for (const file of await files(outDir)) {
    const name = relative(outDir, file).split(sep).join("/");
    if (name === manifestName) continue;

    if (!/^[A-Za-z0-9_.\/-]+$/.test(name) || name.includes(".."))
      throw new Error(`Studio build emitted an unservable file name: ${name}`);

    const extension = Object.keys(types).find((suffix) => name.endsWith(suffix));
    if (!extension)
      throw new Error(`Studio build emitted ${name}, whose type hosts do not know; add it to scripts/hosted-files.ts`);

    lines.push(`${name}\t${types[extension]}`);
  }

  lines.sort();
  await writeFile(join(outDir, manifestName), lines.join("\n") + "\n");
}

export function hostedFiles(): Plugin {
  let outDir = "";
  return {
    name: "studio-hosted-files",
    apply: "build",
    configResolved(config) {
      outDir = resolve(config.root, config.build.outDir);
    },
    async closeBundle() {
      await writeManifest(outDir);
    },
  };
}
