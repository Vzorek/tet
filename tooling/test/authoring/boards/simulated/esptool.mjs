// `esptool` for the dry run, as ../esptool.mjs uses it, on the simulated table.
import { readFile, writeFile } from "node:fs/promises";
import { ask } from "./table.mjs";

const args = process.argv.slice(2), port = args[args.indexOf("--port") + 1], at = args.findIndex((arg) => /^(flash-id|read-flash|verify-flash|erase-flash|write-flash)$/.test(arg));
const [command, ...rest] = args.slice(at);

if (command === "flash-id") console.log(await ask("chip", { port }));
else if (command === "read-flash") await writeFile(rest[2], Buffer.from(await ask("read", { port, offset: Number(rest[0]), size: Number(rest[1]) }), "base64"));
else if (command === "erase-flash") await ask("erase", { port });
else if (command === "write-flash") {
  const files = rest.filter((_, i) => i >= rest.findIndex((arg) => arg.startsWith("0x"))), out = [];
  for (let i = 0; i < files.length; i += 2) out.push([Number(files[i]), (await readFile(files[i + 1])).toString("base64")]);
  await ask("write", { port, files: out });
} else {
  const files = rest.slice(rest.findIndex((arg) => arg.startsWith("0x")));
  for (let i = 0; i < files.length; i += 2) {
    const kept = await readFile(files[i + 1]), there = Buffer.from(await ask("read", { port, offset: Number(files[i]), size: kept.length }), "base64");
    if (!kept.equals(there)) { console.error("Verification failed"); process.exit(2); }
  }
}
