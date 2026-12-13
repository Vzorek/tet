import assert from "node:assert/strict";
import { readFile } from "node:fs/promises";
import { fileURLToPath } from "node:url";
import ts from "typescript";

/*
 * A game folder that `tet test` and `tet studio` open holds a `.ts` copy of each devices/ screen helper it uses
 * (docs/screens.md). The helper's tests run on the original and on every copy, so that a copy that drifts fails them.
 */

const tet = new URL("../../../", import.meta.url);

/**
 * The original helper `devices/<device>/screen.js` and each copy `ts/games/<copy>`, as a name and a URL to import. A copy
 * must declare every interface and type of the helper's screen.d.ts.
 */
export async function screenHelpers(device: string, copies: string[]): Promise<[name: string, href: string][]> {
  const original = new URL(`devices/${device}/`, tet);
  const types = await readFile(fileURLToPath(new URL("screen.d.ts", original)), "utf8");
  const declarations = types.match(/^export (interface [^]*?^}|type .*;)$/gm)!;
  const helpers: [string, string][] = [[`devices/${device}/screen.js`, new URL("screen.js", original).href]];

  for (const copy of copies) {
    const text = await readFile(fileURLToPath(new URL(`ts/games/${copy}`, tet)), "utf8");
    for (const declaration of declarations)
      assert.ok(text.includes(declaration), `${copy} declares ${declaration.split("\n")[0]}`);

    // The copy's name keeps two copies of the same text apart, as a module each.
    const code = ts.transpileModule(text, { compilerOptions: { target: ts.ScriptTarget.ES2022, module: ts.ModuleKind.ESNext } })
      .outputText + `\n// ${copy}\n`;
    helpers.push([`ts/games/${copy}`, "data:text/javascript," + encodeURIComponent(code)]);
  }

  return helpers;
}
