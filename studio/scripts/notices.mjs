// dist/THIRD-PARTY-NOTICES.txt, after `vite build`: the npm packages Studio is built from, and what its engine's WebAssembly
// is built from (bricks, mQuickJS), from the engine's build directory (STUDIO_WASM_BUILD, as build-wasm.mjs).
import { writeFile } from "node:fs/promises";
import { fileURLToPath } from "node:url";
import { notices } from "../../scripts/notices.mjs";
const root = fileURLToPath(new URL("../", import.meta.url));
await writeFile(root + "dist/THIRD-PARTY-NOTICES.txt", await notices({
  title: "Tet's app: Studio, its compiler and its simulator",
  npm: [root],
  deps: [process.env.STUDIO_WASM_BUILD || root + "build-wasm"],
}));
