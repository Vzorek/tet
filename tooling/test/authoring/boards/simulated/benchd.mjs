// `benchd` for the dry run: `benches`, and the tools of `mcp` that bench.mjs uses, on the simulated table.
import { createInterface } from "node:readline";
import { ask } from "./table.mjs";

if (process.argv[2] === "benches") console.log(await ask("benches"));
else {
  const held = new Set();
  const answer = (id, what) => process.stdout.write(JSON.stringify({ jsonrpc: "2.0", id, ...what }) + "\n");
  for await (const line of createInterface({ input: process.stdin })) {
    const { id, method, params } = JSON.parse(line);
    if (method === "initialize") answer(id, { result: { protocolVersion: params.protocolVersion, capabilities: { tools: {} }, serverInfo: { name: "benchd", version: "0" } } });
    if (method !== "tools/call") continue;
    try {
      const said = await ask(params.name, params.arguments);
      if (params.name === "claim") held.add(Number(/lease (\d+)/.exec(said)[1]));
      answer(id, { result: { content: [{ type: "text", text: said }] } });
    } catch (error) {
      answer(id, { error: { code: -32603, message: error.message } });
    }
  }
  // Claims end with the session that made them.
  for (const lease of held) await ask("release", { lease });
}
