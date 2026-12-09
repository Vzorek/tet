import { McpServer } from "@modelcontextprotocol/sdk/server/mcp.js";
import { StdioServerTransport } from "@modelcontextprotocol/sdk/server/stdio.js";
import { z } from "zod";
import { runProject } from "./operations.mjs";
export async function startMcp(workspace) {
  const server = new McpServer({ name: "tet", version: "0.1.0" });
  let queue = Promise.resolve();
  function tool(name, description, schema, fn) {
    server.registerTool(name, { description, inputSchema: schema }, (args) => {
      const task = queue
        .catch(() => {})
        .then(async () => {
          try {
            const result = await fn(args);
            return {
              content: [{ type: "text", text: JSON.stringify(result) }],
              isError: result.ok === false,
            };
          } catch (e) {
            return {
              content: [{ type: "text", text: String(e.message ?? e) }],
              isError: true,
            };
          }
        });
      queue = task;
      return task;
    });
  }
  tool(
    "read_project",
    "Read the bound TET workspace and its revision. Files are relative paths; no access outside this workspace.",
    {},
    () => workspace.read(),
  );
  tool(
    "write_project",
    "Replace project files using the revision from read_project. Refuses concurrent edits.",
    {
      revision: z.string(),
      project: z.object({
        version: z.literal(1),
        name: z.string(),
        active: z.string(),
        files: z.record(z.string(), z.string()),
        directories: z.array(z.string()).optional(),
      }),
    },
    ({ project, revision }) => workspace.save(project, revision),
  );
  tool(
    "build",
    "Compile and verify the current game. Returns diagnostics and package hex.",
    {},
    async () => {
      const r = await runProject((await workspace.read()).project);
      return {
        ...r,
        packageBytes: undefined,
        packageHex: r.packageBytes
          ? Buffer.from(r.packageBytes).toString("hex")
          : undefined,
      };
    },
  );
  tool(
    "run_scenario",
    "Build the current source and run scenario.json through the real runtime. Returns final device state, action acceptance and trace.",
    {},
    async () => {
      const r = await runProject((await workspace.read()).project, {
        simulate: true,
      });
      return { ...r, packageBytes: undefined };
    },
  );
  await server.connect(new StdioServerTransport());
  return server;
}
