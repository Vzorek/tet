/** A file the editor's TypeScript language service knows beside the open ones: its text and its `file://` URI. */
export interface EditorLib {
  content: string;
  filePath: string;
}

/**
 * The project's TypeScript files, as the editor's language service should see them though they are not open: it knows
 * only open files and its extra libraries, so a relative import of a file nobody opened, such as `./router-view.js`,
 * would not resolve. With each `.ts` file here, `./router-view.js` finds `router-view.ts`, as the build finds it.
 */
export function projectLibs(
  files: Record<string, string>,
  root = "file:///project/",
): EditorLib[] {
  return Object.entries(files)
    .filter(([name]) => name.endsWith(".ts"))
    .map(([name, content]) => ({ content, filePath: root + name }));
}
