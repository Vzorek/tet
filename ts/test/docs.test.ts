import assert from "node:assert/strict";
import { execFileSync } from "node:child_process";
import { existsSync, readFileSync } from "node:fs";
import { dirname, join } from "node:path";
import { test } from "node:test";
import { fileURLToPath } from "node:url";

// The links of the docs and READMEs, and the names of docs in code, lead to files that are there.

const root = fileURLToPath(new URL("../../../", import.meta.url));
// As the repository has them, or will: without what .gitignore names.
const files = execFileSync("git", ["-C", root, "ls-files", "-z", "--cached", "--others", "--exclude-standard"],
  { encoding: "utf8" }).split("\0").filter(file => file && existsSync(join(root, file)) &&
    /(\.(md|ts|mjs|js|hpp|cpp|py|txt|cmake|csv|html|yml|defaults)|\/CMakeLists\.txt)$/.test(file));
const read = (file: string): string => readFileSync(join(root, file), "utf8");

/** GitHub's anchors of a page's headings. */
function anchors(file: string): Set<string> {
  const seen = new Map<string, number>(), all = new Set<string>();
  for (const [, title] of read(file).replace(/^(```|~~~)[\s\S]*?^\1/gm, "").matchAll(/^#{1,6} (.+)$/gm)) {
    const slug = title.replace(/\[([^\]]*)\]\([^)]*\)/g, "$1").trim().toLowerCase().replace(/[^\p{L}\p{N}_ -]/gu, "").replace(/ /g, "-");
    const times = seen.get(slug) ?? 0;
    seen.set(slug, times + 1);
    all.add(times ? `${slug}-${times}` : slug);
  }
  return all;
}

test("relative links in Markdown lead to files and headings", () => {
  const broken: string[] = [];
  for (const file of files.filter(file => file.endsWith(".md"))) {
    const text = read(file).replace(/^ *(```|~~~)[\s\S]*?^ *\1/gm, block => block.replace(/[^\n]/g, " "));
    for (const match of text.matchAll(/\]\(([^)\s]*)\)/g)) {
      const [path, anchor] = match[1].split("#");
      if (/^[a-z][a-z+.-]*:/i.test(path)) continue;
      const line = text.slice(0, match.index).split("\n").length;
      const target = path ? join(dirname(file), path) : file;
      if (!existsSync(join(root, target))) broken.push(`${file}:${line}: ${match[1]}`);
      else if (anchor && target.endsWith(".md") && !anchors(target).has(anchor)) broken.push(`${file}:${line}: no heading ${match[1]}`);
    }
  }
  assert.deepEqual(broken, []);
});

test("docs named in code are there", () => {
  const broken: string[] = [];
  for (const file of files.filter(file => !file.endsWith(".md"))) {
    for (const [index, line] of read(file).split("\n").entries()) {
      for (const [name] of line.matchAll(/(?<![\w./:-])(?:[\w-]+\/)*docs\/[\w/-]+\.md/g)) {
        if (!existsSync(join(root, name))) broken.push(`${file}:${index + 1}: ${name}`);
      }
    }
  }
  assert.deepEqual(broken, []);
});

test("every page of docs/ is in its index", () => {
  const index = read("docs/README.md");
  const missing = files.filter(file => /^docs\/[^/]+\.md$/.test(file) && file !== "docs/README.md" && !index.includes(`(${file.slice(5)})`));
  assert.deepEqual(missing, []);
});

// The repository is published at github.com/Vzorek/tet; its links there are checked against the files here, offline.
test("links to the repository on GitHub lead to files that are here", () => {
  const broken: string[] = [];
  for (const file of files) {
    for (const [index, line] of read(file).split("\n").entries()) {
      for (const [, path] of line.matchAll(/github\.com\/Vzorek\/tet\/blob\/main\/([\w./-]*[\w.-])(?=[#"')\s]|$)/g)) {
        if (!existsSync(join(root, path))) broken.push(`${file}:${index + 1}: ${path}`);
      }
    }
  }
  // Studio's Help menu names its pages by `docs("<page>")`, on that address.
  const studio = "studio/src/main.ts";
  for (const [index, line] of read(studio).split("\n").entries()) {
    for (const [, page] of line.matchAll(/\bdocs\("([^"]+)"\)/g)) {
      if (!existsSync(join(root, "docs", page.split("#")[0]))) broken.push(`${studio}:${index + 1}: docs/${page}`);
    }
  }
  assert.ok(read(studio).includes('"https://github.com/Vzorek/tet/blob/main/docs/" + page'), "Studio's Help leads to the repository's docs");
  assert.deepEqual(broken, []);
});
