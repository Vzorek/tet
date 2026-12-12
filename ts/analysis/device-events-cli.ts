// Writes deviceEventsDeclaration() between the `device events` markers of games/authoring.d.ts:
// `npm run declare:devices` after a device type's events change (docs/screens.md).
import { readFile, writeFile } from "node:fs/promises";
import { fileURLToPath } from "node:url";
import { deviceEventsDeclaration } from "./device-types.js";

/** The authoring declarations with `declaration` between the markers. */
export function withDeviceEvents(text: string, declaration: string): string {
  const begin = text.indexOf("\n", text.indexOf("// device events:")) + 1;
  const end = text.indexOf("// end of device events");
  if (begin <= 0 || end < begin) throw Error("games/authoring.d.ts has no device events markers");
  return text.slice(0, begin) + declaration + text.slice(end);
}

if (process.argv[1] === fileURLToPath(import.meta.url)) {
  const path = fileURLToPath(new URL("../../games/authoring.d.ts", import.meta.url));
  await writeFile(path, withDeviceEvents(await readFile(path, "utf8"), deviceEventsDeclaration()));
}
