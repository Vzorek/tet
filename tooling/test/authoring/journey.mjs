import assert from "node:assert/strict";
import { spawn, spawnSync } from "node:child_process";
import { mkdir, mkdtemp, rm, writeFile } from "node:fs/promises";
import { tmpdir } from "node:os";
import { join, resolve } from "node:path";

/**
 * What the authoring journeys share (docs/development.md#authoring-journeys): an author's way through the installed `tet`,
 * a folder and a browser, step by step. Each step checks facts by itself and leaves what the author saw, a picture or the
 * terminal's text, for a person to review: is it clear what to do next, is the result seen, is the wording right?
 *
 *     TET_TGZ=build/tet.tgz node tooling/test/authoring/<journey>.mjs
 *
 * The pictures and review.html go to $TET_REVIEW/<journey> (build/authoring by default). They are never compared.
 */
const repo = resolve(import.meta.dirname, "../../..");

/** A port that no system has: a journey must never open a real board's. */
export const noBoard = "/nonexistent/tet-test-no-board";

const escaped = (text) => String(text).replace(/[&<>"]/g, (c) => ({ "&": "&amp;", "<": "&lt;", ">": "&gt;", '"': "&quot;" })[c]);

/** Waits until `done` gives something true, and returns it. */
export async function until(done, what, ms = 60_000) {
  const end = Date.now() + ms;
  for (;;) {
    const value = await done();
    if (value) return value;
    if (Date.now() > end) throw new Error(`Timed out waiting for ${what}`);
    await new Promise((next) => setTimeout(next, 100));
  }
}

/** Installs the package as an author does, once per run: the path of its `tet`. */
async function install(base) {
  const tgz = resolve(process.env.TET_TGZ ?? join(repo, "build/tet.tgz"));
  const prefix = join(base, "installed");
  await mkdir(prefix);
  const { status, stderr } = spawnSync("npm", ["install", "-g", "--prefix", prefix, "--no-audit", "--no-fund", tgz], { encoding: "utf8" });
  assert.equal(status, 0, stderr);
  return join(prefix, "bin/tet");
}

/**
 * Runs the journey `name`: `play(j)` gets
 * - `j.folder`: an empty folder of its own; `j.tet(...args)`: the installed command run to its end, `{ status, stdout, stderr }`;
 * - `j.serve(...args)`: `tet studio` or `tet root` started, `{ url, output(), stop() }`;
 * - `j.refused(...args)`: `tet studio` or `tet root` that should not start, run to its end, `{ status, output }`;
 * - `j.env`: the environment of every command, for a program of the journey's own that starts `tet`;
 * - `j.page(options)`: a new browser window whose page errors fail the journey, unless `j.allowed` matches them;
 * - `j.tab(page.context())`: one more tab in the window of `page`, watched for errors as it is;
 * - `j.step(title, { goal, expect }, run)`: one step of the author. `goal` is what they want to do, `expect` what they should
 *   see; `run({ shot, text })` acts and checks, and keeps what they saw: `shot(page, caption)`, `text(caption, output)`.
 */
export async function journey(name, title, play) {
  const { chromium } = await import(process.env.PLAYWRIGHT_MODULE || "playwright");
  const base = await mkdtemp(join(tmpdir(), `tet-${name}-`));
  const review = join(resolve(process.env.TET_REVIEW ?? join(repo, "build/authoring")), name);
  await rm(review, { recursive: true, force: true });
  await mkdir(review, { recursive: true });
  const env = { ...process.env, HOME: join(base, "home"), NO_COLOR: "1" };
  await mkdir(env.HOME);
  const running = new Set(), steps = [], problems = [];
  let browser, failure, pictures = 0;

  const j = {
    base,
    env,
    /** Errors in a page that are no fault: the page asks for an agent session to watch, which 404 says there is none. */
    allowed: [/404 \(Not Found\).*\/api\/tet\/session\/watch$/],
    folder: join(base, "my-game"),
    tet(...args) {
      const { status, stdout, stderr, error } = spawnSync(j.command, args, { cwd: base, env, encoding: "utf8", timeout: 180_000 });
      if (error) throw error;
      return { status, stdout, stderr };
    },
    async serve(kind, ...args) {
      assert.ok(["studio", "root"].includes(kind), "only studio and root serve");
      const board = args.includes("--port") || args.includes("--session") ? [] : ["--port", noBoard];
      const child = spawn(j.command, [kind, ...args, ...board, ...(kind === "studio" && !args.includes("--no-open") ? ["--no-open"] : [])],
        { cwd: base, env });
      let output = "", ended = false;
      for (const stream of [child.stdout, child.stderr]) stream.on("data", (bytes) => (output += bytes));
      const exit = new Promise((done) => child.on("exit", () => { ended = true; running.delete(child); done(); }));
      running.add(child);
      const url = await until(() => {
        if (ended) throw new Error(`tet ${kind} ended: ${output}`);
        return /https?:\/\/\S+/.exec(output)?.[0];
      }, `the address of tet ${kind}`);
      return { url, output: () => output, async stop() { child.kill("SIGINT"); await exit; } };
    },
    async refused(kind, ...args) {
      assert.ok(["studio", "root"].includes(kind), "only studio and root serve");
      const board = args.includes("--port") ? [] : ["--port", noBoard];
      const child = spawn(j.command, [kind, ...args, ...board, ...(kind === "studio" ? ["--no-open"] : [])], { cwd: base, env });
      let output = "", status;
      for (const stream of [child.stdout, child.stderr]) stream.on("data", (bytes) => (output += bytes));
      running.add(child);
      child.on("close", (code) => { status = code; running.delete(child); });
      await until(() => status !== undefined, `tet ${kind} to refuse: ${output}`);
      return { status, output };
    },
    async page(options = {}) {
      const context = await browser.newContext({ viewport: { width: 1440, height: 900 }, colorScheme: "light", ...options });
      await context.grantPermissions(["clipboard-read", "clipboard-write"]);
      return j.tab(context);
    },
    async tab(context) {
      const page = await context.newPage();
      const problem = (text) => { if (!j.allowed.some((pattern) => pattern.test(text))) problems.push(text); };
      page.on("pageerror", (error) => problem(error.message));
      page.on("console", (message) => { if (message.type() === "error") problem(`${message.text()} ${message.location().url ?? ""}`.trim()); });
      return page;
    },
    async step(stepTitle, { goal, expect }, run) {
      const step = { title: stepTitle, goal, expect, seen: [] };
      steps.push(step);
      console.log(`${name} ${steps.length}. ${stepTitle}`);
      const shot = async (page, caption = "") => {
        const file = `${String(++pictures).padStart(2, "0")}.png`;
        await page.screenshot({ path: join(review, file) });
        step.seen.push({ file, caption });
      };
      try {
        await run({ shot, text: (caption, output) => step.seen.push({ caption, output }) });
        assert.deepEqual(problems, [], "errors in the page");
      } catch (error) {
        step.failed = error.stack;
        for (const context of browser.contexts()) for (const page of context.pages()) await shot(page, "when it failed").catch(() => {});
        throw error;
      }
    },
  };

  try {
    j.command = await install(base);
    browser = await chromium.launch({ headless: true, executablePath: process.env.CHROMIUM_PATH });
    await play(j);
  } catch (error) {
    failure = error;
  } finally {
    await browser?.close();
    for (const child of running) child.kill("SIGKILL");
    await rm(base, { recursive: true, force: true });
    await writeFile(join(review, "review.html"), page(title, steps));
  }

  console.log(`${name}: ${failure ? "failed" : "passed"}, ${steps.length} steps, ${join(review, "review.html")}`);
  if (failure) { console.error(failure); process.exitCode = 1; }
}

/** The journey on one page, in order. */
function page(title, steps) {
  const seen = ({ file, caption, output }) => `<figure><figcaption>${escaped(caption)}</figcaption>${
    file ? `<a href="${file}"><img src="${file}" alt=""></a>` : `<pre>${escaped(output)}</pre>`}</figure>`;
  return `<!doctype html><meta charset="utf-8"><title>${escaped(title)}</title>
<style>body{font:16px/1.5 system-ui;max-width:1100px;margin:2rem auto;padding:0 1rem}img{width:100%;border:1px solid #bbb}
pre{background:#f3f3f3;padding:1rem;overflow:auto}figure{margin:1rem 0}.failed{color:#b00020}</style>
<h1>${escaped(title)}</h1>${steps.map((step, i) => `<section><h2>${i + 1}. ${escaped(step.title)}</h2>
<p><b>Wants:</b> ${escaped(step.goal)}<br><b>Should see:</b> ${escaped(step.expect)}</p>${step.seen.map(seen).join("")}${
  step.failed ? `<pre class="failed">${escaped(step.failed)}</pre>` : ""}</section>`).join("\n")}\n`;
}
