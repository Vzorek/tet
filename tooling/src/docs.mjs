import { readFile, readdir } from "node:fs/promises";
import { fileURLToPath } from "node:url";
const folder = new URL("../dist/docs/", import.meta.url);
/** A page of the manual by its name, or the index without one. The package holds the pages of its own version. */
export async function docsPage(name) {
  const pages = (await readdir(folder)).map((file) => file.slice(0, -3));
  const wanted = name?.toLowerCase().replace(/\.md$/, "") ?? "readme";
  const page = pages.find((it) => it.toLowerCase() === wanted);
  if (!page)
    throw Error(
      `There is no page "${name}". There are: ${pages.filter((it) => it !== "README").join(", ")}`,
    );
  const text = await readFile(new URL(page + ".md", folder), "utf8");
  return name
    ? text
    : `${text}\nRead a page with \`tet docs <page>\`, such as \`tet docs rules\`. The files are in ${fileURLToPath(folder)}\n`;
}
