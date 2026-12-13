// Build-time repository adapters. The resulting package never traverses outside itself.
import { build } from "esbuild";
import { cp, mkdir, readdir, writeFile, readFile, rm, access } from "node:fs/promises";
import { fileURLToPath, pathToFileURL } from "node:url";
const root = new URL("../", import.meta.url);
await mkdir(new URL("dist", root), { recursive: true });
await build({
  entryPoints: [fileURLToPath(new URL("src/shared.ts", root))],
  outfile: fileURLToPath(new URL("dist/shared.mjs", root)),
  bundle: true,
  platform: "node",
  format: "esm",
  packages: "external",
  alias: { esbuild: "esbuild-wasm/esm/browser.js" },
  // A file's text, as Vite gives it to Studio for `?raw`.
  plugins: [
    {
      name: "raw",
      setup(builder) {
        builder.onResolve({ filter: /\?raw$/ }, (args) => ({
          path: fileURLToPath(new URL(args.path.slice(0, -"?raw".length), pathToFileURL(args.resolveDir + "/"))),
          namespace: "raw",
        }));
        builder.onLoad({ filter: /.*/, namespace: "raw" }, async (args) => ({ contents: await readFile(args.path, "utf8"), loader: "text" }));
      },
    },
  ],
});
await rm(new URL("dist/web", root), { recursive: true, force: true });
await cp(new URL("../studio/dist", root), new URL("dist/web", root), {
  recursive: true,
});
await cp(
  new URL("../ts/games/authoring.d.ts", root),
  new URL("dist/authoring.d.ts", root),
);
await cp(
  new URL("../ts/verification/model.ts", root),
  new URL("dist/model.ts", root),
);
await cp(
  new URL("../studio/simulator/schwi.d.ts", root),
  new URL("dist/schwi.d.ts", root),
);
await cp(
  new URL("project-agents.md", root),
  new URL("dist/project-agents.md", root),
);
// The manual, for `tet docs`. The words it uses are a page of it there.
await rm(new URL("dist/docs", root), { recursive: true, force: true });
await mkdir(new URL("dist/docs", root));
for (const name of [...(await readdir(new URL("../docs", root))), "../CONTEXT.md"])
  if (name.endsWith(".md")) {
    const text = await readFile(new URL("../docs/" + name, root), "utf8");
    await writeFile(
      new URL("dist/docs/" + name.replace("../", ""), root),
      text.replaceAll("](../CONTEXT.md", "](CONTEXT.md"),
    );
  }
// The admin page, served at /admin/, and its WebAssembly for Node: the workspace and the root (docs/admin-internals.md#tet-studio-and-tet-root).
await rm(new URL("dist/admin", root), { recursive: true, force: true });
await cp(new URL("../admin/web", root), new URL("dist/admin", root), {
  recursive: true,
});
const wasm = process.env.STUDIO_WASM_BUILD
  ? pathToFileURL(process.env.STUDIO_WASM_BUILD.replace(/\/?$/, "/"))
  : new URL("../studio/build-wasm/", root);
await rm(new URL("dist/host", root), { recursive: true, force: true });
await mkdir(new URL("dist/host", root));
for (const name of ["tet_host.js", "tet_host.wasm"])
  await cp(new URL(name, wasm), new URL("dist/host/" + name, root));
await writeFile(new URL("dist/package.json", root), '{"type":"module"}\n');
for (const name of [
  "wasm/tet_simulator.js",
  "wasm/tet_simulator.wasm",
  "deployment-core/root.js",
  "deployment-core/root.wasm",
]) {
  await access(new URL("dist/web/" + name, root));
}
// Refuse a missing or unbuilt Studio entry point.
const html = await readFile(new URL("dist/web/index.html", root), "utf8");
if (!html.includes("assets/"))
  throw Error("Build Studio before assembling TET tooling");
// Tet's licence, and the notices of what the package carries built in: Studio and the WebAssembly, whose sources are those of
// Studio's engine. Its npm dependencies come with their own licences when npm installs them.
await cp(new URL("../LICENSE", root), new URL("LICENSE", root));
await cp(new URL("dist/web/THIRD-PARTY-NOTICES.txt", root), new URL("THIRD-PARTY-NOTICES.txt", root));

