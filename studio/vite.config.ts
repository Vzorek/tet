import { defineConfig } from "vite";
import { existsSync, readFileSync, realpathSync } from "node:fs";
import { hostedFiles } from "./scripts/hosted-files.ts";
const dependencies = JSON.parse(
  readFileSync(new URL("./package.json", import.meta.url), "utf8"),
).dependencies;
export default defineConfig({
  base: "./",
  plugins: [hostedFiles()],
  optimizeDeps: {
    exclude: Object.keys(dependencies).filter(
      (name) =>
        name.startsWith("@codingame/") ||
        name === "monaco-editor" ||
        name === "vscode",
    ),
  },
  server: {
    headers: {
      "Cross-Origin-Opener-Policy": "same-origin",
      "Cross-Origin-Embedder-Policy": "require-corp",
    },
    fs: { allow: ["..", ...(existsSync("../.bricks") ? [realpathSync("../.bricks")] : [])] },
  },
  preview: {
    headers: {
      "Cross-Origin-Opener-Policy": "same-origin",
      "Cross-Origin-Embedder-Policy": "require-corp",
    },
  },
  worker: { format: "es" },
  build: { target: "es2022" },
});
